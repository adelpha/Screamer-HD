#pragma once
// (ours) The rain's shaders (GlScene::Impl::draw_rain, gl_scene.cpp): the wet road with the haze,
// the falling drops, their splashes, the cars' spray and the drops on the camera's glass. All of
// them are drawn over the finished picture, against its depths (resolved into a texture).
// Positions are world units from the eye, world axes, unless they say otherwise; a metre is about
// 212 units (impacts.h).

namespace scr::video {

constexpr const char* kRainHash = R"(
// Three numbers of 0..1 out of three whole ones (pcg3d).
vec3 hash3(ivec3 q) {
    uvec3 v = uvec3(q) * 1664525u + 1013904223u;
    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
    v ^= v >> 16u;
    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
    return vec3(v >> 8u) / 16777216.0;
}
)";

// The rain on the cars (the objects' program, before kSceneFs): beads that sit, drops that run with
// their trails (down the sides, back along the car at speed), drops landing, and the film of water
// between them. Laid out on each part's own faces, so that it goes with the car.
constexpr const char* kCarRainFunc = R"(
#define CAR_RAIN
in vec3 v_obj;            // where on the part, and its way out there (times 1 / z where v_plain is 0)
in vec3 v_obj_n;
flat in int v_plain;
flat in mat3 v_to_cam;    // the part's axes -> the camera's
uniform float u_wet;      // how wet the cars are (0: dry)
uniform float u_wet_time; // seconds (wrapped)
uniform float u_wet_down; // how far the drops running down have gone (units, wrapped)
flat in vec3 v_wet_car;   // this car's: how far those blown back have gone (wrapped), how much they are blown back
                          // rather than run down, how many of the sitting ones the wind has left (0 .. 1)
const float kRunCell = 24.0, kDownLong = 168.0, kBackLong = 336.0;  // the running drops' lanes (GlScene::Impl::kWetDown, kWetBack)
vec2 g_lean = vec2(0.0);  // where in the drop, -1 .. 1 along the two axes of the face
float g_bead = 0.0;       // how much of the pixel is a drop
float g_trail = 0.0;      // or the trail of one
float g_hit = 0.0;        // or one landing
float g_film = 0.0;       // the water between them: 0 .. 1, in patches
float g_unit = 1.0;       // a pixel's size there
void drop(vec2 q, float radius, float strong) {
    float r = length(q), soft = clamp(1.5 * g_unit / radius, 0.12, 1.0);
    float b = (1.0 - smoothstep(1.0 - soft, 1.0, r)) * strong;
    if (b > g_bead) {
        g_bead = b;
        g_lean = q;
    }
}
void sitting(vec2 p, float cell, int layer, float many, float strong) {
    const mat2 turned = mat2(0.86, 0.51, -0.51, 0.86);  // (askew, so that they stand in no rows along the car)
    p = turned * p / cell;
    ivec2 i = ivec2(floor(p));
    vec3 h = hash3(ivec3(i, layer));
    float t = u_wet_time * 0.09375 + h.z;
    vec3 g = hash3(ivec3(i, layer + 20 + int(mod(floor(t), 96.0))));
    // (the wind takes them one at a time, the biggest first, and leaves the smallest)
    float left = v_wet_car.z, stays = smoothstep(0.0, 0.05, many * left - g.z * (0.6 + 0.4 * left + 0.8 * g.x * (1.0 - left)));
    if (stays <= 0.0) return;
    float age = fract(t), R = stays * mix(0.6, 1.0, left) * (0.12 + 0.11 * g.x) * smoothstep(0.0, 0.05, age) * (1.0 - smoothstep(0.85, 1.0, age));
    if (R < 0.01) return;
    vec2 q = fract(p) - (0.32 + 0.36 * h.xy);
    // (not quite round)
    float a = atan(q.y, q.x);
    q /= R * (1.0 + 0.09 * sin(a * 2.0 + h.x * 6.3) + 0.06 * sin(a * 3.0 + h.y * 6.3));
    if (dot(q, q) < 1.0) drop(q * turned, R * cell, strong);
}
// (p.y: the way it runs)
void running(vec2 p, int layer, float gone, float far, float big, float many, float strong) {
    p.x /= kRunCell;
    // (blown: straighter, longer, with a shorter trail behind each, so that they are seen to stream)
    bool blown = layer == 1 || (layer >= 6 && layer < 10);
    float bends = blown ? 0.3 : 1.0, tail = far * (layer >= 10 ? 0.4 : blown ? 0.5 : 0.85);
    int col = int(floor(p.x));
    vec3 h = hash3(ivec3(col, 9, layer));
    float along = (p.y - gone * (4.0 + floor(h.x * 6.0)) / 8.0) / far + h.y * 13.0;
    vec3 g = hash3(ivec3(col, int(floor(along)) & 63, layer + 1));
    float size = smoothstep(0.0, 0.12, many - g.z);
    if (size <= 0.0) return;
    float mid = 0.5 + 0.22 * (g.x - 0.5) + 0.09 * sin(p.y * 0.07 * bends + h.z * 30.0) + 0.05 * sin(p.y * 0.19 * bends + h.y * 30.0);
    float x = (fract(p.x) - mid) * kRunCell, y = (fract(along) - 0.92) * far, R = (2.0 + 1.0 * g.y) * big * size;
    float w = R * 0.55 * sqrt(max(1.0 + y / tail, 0.0));  // its trail, thinner the further back
    if (y < 0.0 && w > 0.0) {
        float a = abs(x) / w, soft = clamp(1.5 * g_unit / w, 0.2, 1.0);
        g_trail = max(g_trail, (1.0 - smoothstep(1.0 - soft, 1.0 + soft * 0.3, a)) * min(1.0, w / g_unit) * strong);
        if (g_trail > g_bead) g_lean = vec2(clamp(x / w, -1.0, 1.0) * 0.6, 0.0);
    }
    vec2 q = vec2(x, y > 0.0 ? y : y * (blown ? 0.35 : 0.6)) / R;
    if (dot(q, q) < 1.0) drop(q, R, strong);
}
// droplets (their lanes and themselves so much smaller)
void droplets(vec2 p, float smaller, int layer, float many, float strong) {
    g_unit *= smaller;
    running(p * smaller, layer, u_wet_down * 2.0, kDownLong * 0.5, 2.0, many, strong);
    g_unit /= smaller;
}
// a drop landing: a white fleck that bursts and is gone
void landing(vec2 p, float cell, float many) {
    p /= cell;
    ivec2 i = ivec2(floor(p));
    float t = u_wet_time * 8.0 + hash3(ivec3(i, 71)).x;
    vec3 g = hash3(ivec3(i, 72 + int(mod(floor(t), 1024.0))));
    if (g.z > many) return;
    float age = fract(t);
    vec2 q = (fract(p) - (0.3 + 0.4 * g.xy)) * cell;
    float a = atan(q.y, q.x), r = length(q) / (2.0 + 7.0 * age);
    r *= 1.0 + 0.2 * sin(a * 3.0 + g.x * 20.0) + 0.12 * sin(a * 7.0 + g.y * 20.0);
    g_hit = max(g_hit, exp(-r * r * 1.6) * (1.0 - age) * (1.0 - age));
}
float patches(vec2 p, int layer) {
    ivec2 i = ivec2(floor(p));
    vec2 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(hash3(ivec3(i, layer)).x, hash3(ivec3(i + ivec2(1, 0), layer)).x, f.x),
               mix(hash3(ivec3(i + ivec2(0, 1), layer)).x, hash3(ivec3(i + ivec2(1, 1), layer)).x, f.x), f.y);
}
// The water where this pixel is (g_...), and its two axes on the face (camera space).
// unit: a pixel's size there; what is too fine for it is left out.
void car_water(float iz, float unit, out vec3 across, out vec3 along) {
    vec3 at = v_plain != 0 ? v_obj : v_obj / iz, on = abs(v_obj_n);
    float fine = 1.0 - smoothstep(1.2, 2.6, unit), coarse = 1.0 - smoothstep(3.0, 7.0, unit);
    g_unit = max(unit, 0.05);
    float many = min(u_wet, 1.5), back = v_wet_car.y;
    vec2 p;
    bool top = on.y > on.x * 1.2 && on.y > on.z * 0.9;
    if (v_obj_n.y < 0.0 && v_obj_n.z > on.x && v_obj_n.z > on.y * 0.2) top = false;  // (a bumper leaning under the car is still its tail)
    if (top) {  // blown back (the front is towards -z)
        across = vec3(1.0, 0.0, 0.0), along = vec3(0.0, 0.0, 1.0);
        p = at.xz;
    } else if (on.x > on.z) {  // the sides: down, and back the faster it goes
        across = vec3(0.0, 0.0, 1.0), along = vec3(0.0, -1.0, 0.0);
        p = vec2(at.z, -at.y);
    } else {
        across = vec3(1.0, 0.0, 0.0), along = vec3(0.0, -1.0, 0.0);
        p = vec2(at.x, -at.y);
    }
    g_film = smoothstep(0.25, 0.75, 0.65 * patches(top ? p / vec2(38.0, 110.0) : p / vec2(38.0, 60.0), 40) + 0.35 * patches(p / vec2(13.0, 40.0), 41));
    if (coarse > 0.0) {
        if (top) {
            running(p, 1, v_wet_car.x, kBackLong, 1.0, (0.08 + 0.62 * back) * many, coarse);
            running(p + vec2(12.0, 0.0), 8, v_wet_car.x, kDownLong, 0.8, 0.55 * back * many, coarse);
            if (v_obj_n.y > 0.0) landing(p, 30.0, 0.4 * many);
        } else if (on.x > on.z) {
            running(p, 2, u_wet_down, kDownLong, 1.0, 0.55 * (1.0 - back) * many, coarse);
            float had = g_bead + g_trail;
            running(p.yx, 6, v_wet_car.x, kBackLong, 1.0, 0.7 * back * many, coarse);
            running(p.yx + vec2(12.0, 0.0), 9, v_wet_car.x, kDownLong, 0.8, 0.55 * back * many, coarse);
            if (g_bead + g_trail > had) {  // (its way runs along the car)
                across = vec3(0.0, -1.0, 0.0), along = vec3(0.0, 0.0, 1.0);
                p = p.yx;
            }
        } else if (v_obj_n.z < 0.0) {  // the front: down, and up and over it at speed
            running(p, 3, u_wet_down, kDownLong, 1.0, 0.55 * (1.0 - back) * many, coarse);
            float had = g_bead + g_trail;
            running(-p, 7, v_wet_car.x, kBackLong, 1.0, 0.7 * back * many, coarse);
            if (g_bead + g_trail > had) across = -across, along = -along;
        } else {  // the tail, out of the wind: many small ones run down it, the more the fewer sit
            running(p, 3, u_wet_down, kDownLong, 0.85 - 0.2 * back, (0.35 - 0.15 * back) * many, coarse);
            droplets(p + vec2(7.0, 0.0), 1.55, 10, (0.4 + 0.3 * back) * many, coarse);
            droplets(p + vec2(3.0, 40.0), 2.1, 12, (0.35 + 0.4 * back) * many, coarse);
            droplets(p + vec2(16.0, 90.0), 2.3, 14, 0.75 * back * many, coarse);
        }
        if (g_bead <= 0.0 && g_trail < 0.3) sitting(p, 19.0, 4, 0.8 * many, coarse);
        if (g_bead <= 0.0 && g_trail < 0.3 && fine > 0.0) sitting(p + 5.0, 10.0, 5, 0.85 * many, fine);
        g_hit *= coarse;
    }
    across = v_to_cam * across;
    along = v_to_cam * along;
}
)";

// How far things are, and what is above them (after the #version line and kRainHash).
constexpr const char* kRainFunc = R"(
uniform vec4 u_proj;              // cx, cy, fx, fy
uniform vec2 u_size;
uniform mat3 u_c2w;               // camera -> world
uniform vec3 u_eye;               // the eye from the camera's position (world axes)
uniform float u_rain;             // how hard it rains (0..1 and a little more)
uniform sampler2D u_depth;        // the picture's depths (depth_value of kSceneFs)
uniform sampler2DArray u_above;   // the track from straight above (the sun's shadow maps' last layer but the headlights')
uniform mat4 u_above_at;          // from the camera's position -> there
uniform int u_above_on;
float dist_of(float z) { return z <= 0.0 ? 1e9 : exp2((60000.0 - z * 131072.0) / 1386.64); }
// The highest thing of the track at a place (its height from the eye; very low: nothing known there).
float roof(vec2 xz) {
    if (u_above_on == 0) return -1e9;
    vec4 c = u_above_at * vec4(xz.x + u_eye.x, 0.0, xz.y + u_eye.z, 1.0);
    vec2 t = c.xy * 0.5 + 0.5;
    if (any(lessThan(t, vec2(0.0))) || any(greaterThan(t, vec2(1.0)))) return -1e9;
    float z = textureLod(u_above, vec3(t, 4.0), 0.0).r;
    if (z >= 1.0) return -1e9;
    return (c.z - (z * 2.0 - 1.0)) * 20000.0 - u_eye.y;
}
)";

// The wet road: darker, with what is round it reflected (found along the reflected ray in the
// picture itself; the sky where nothing is), smeared downwards as a rough wet surface does, clearer
// in the puddles; rings where drops fall near by. Dry under roofs and in tunnels. And everything
// a little hazier the further it is. (After kSkyFunc, whose sky it uses, and kRainFunc.)
constexpr const char* kWetFs = R"(
uniform sampler2D u_color;   // the picture, with smaller versions
uniform sampler2D u_mask;    // the road (the motion blur's mask): its 1 / z times how much of the pixel it is, and that
uniform vec2 u_ground;       // the eye's place on the ground, in the noise's period
uniform float u_time;        // seconds (wrapped)
out vec4 o_color;
const float kPeriod = 8192.0;
float noise(vec2 x, float cell) {
    x /= cell;
    int n = int(kPeriod / cell);
    vec2 f = fract(x);
    ivec2 i = ivec2(floor(x));
    f = f * f * (3.0 - 2.0 * f);
    ivec2 a = (i % n + n) % n, b = (a + 1) % n;
    int k = int(cell);
    return mix(mix(hash3(ivec3(a, k)).x, hash3(ivec3(b.x, a.y, k)).x, f.x), mix(hash3(ivec3(a.x, b.y, k)).x, hash3(ivec3(b, k)).x, f.x), f.y);
}
// rings running out from where drops fell: how the surface leans
vec2 rings(vec2 x, float cell, float shift) {
    int n = int(kPeriod / cell);
    vec2 g = x / cell + shift;
    ivec2 i = ivec2(floor(g));
    vec3 h = hash3(ivec3((i % n + n) % n, int(shift * 64.0) + 5));
    float t = u_time * 1.6 + h.z;
    vec3 at = hash3(ivec3((i % n + n) % n, 64 + int(mod(floor(t), 1024.0))));
    vec2 q = fract(g) - (0.3 + 0.4 * at.xy);
    float age = fract(t), r = length(q), w = (r - age * 0.3) * 40.0;
    return at.z < 0.6 ? q / max(r, 1e-3) * sin(w) * exp(-w * w * 0.12) * (1.0 - age) : vec2(0.0);
}
bool road_at(ivec2 q, out vec3 p) {
    vec2 m = texelFetch(u_mask, clamp(q, ivec2(0), ivec2(u_size) - 1), 0).rg;
    float d = m.g / max(m.r, 1e-12);
    p = vec3((u_proj.x - float(q.x) - 0.5) / u_proj.z, (u_proj.y - float(q.y) - 0.5) / u_proj.w, -1.0) * d;
    return m.g > 0.95;
}
vec3 slope(ivec2 px, ivec2 way, vec3 p) {
    vec3 a, b;
    bool ga = road_at(px + way, a), gb = road_at(px - way, b);
    return ga && gb ? a - b : ga ? a - p : gb ? p - b : vec3(0.0);
}
// (never right at the horizon: the hills and houses painted there would stand in it as dark bands)
vec3 sky_towards(vec3 d) {
    d = normalize(d);
    d.y = max(d.y, 0.2);
    return u_has_pano != 0 ? overcast(sky_of(d)) : vec3(0.5, 0.53, 0.57);
}
// the haze: one grey, the sky's low down on all sides
vec3 haze() { return 0.25 * (sky_towards(vec3(1.0, 0.2, 0.3)) + sky_towards(vec3(-0.3, 0.2, 1.0)) + sky_towards(vec3(-1.0, 0.2, -0.3)) + sky_towards(vec3(0.3, 0.2, -1.0))); }
void main() {
    ivec2 px = ivec2(gl_FragCoord.xy);
    vec4 c = texelFetch(u_color, px, 0);
    vec3 ray = vec3((u_proj.x - gl_FragCoord.x) / u_proj.z, (u_proj.y - gl_FragCoord.y) / u_proj.w, -1.0);
    float d = dist_of(texelFetch(u_depth, px, 0).r);
    vec2 m = texelFetch(u_mask, px, 0).rg;
    if (m.g > 0.01) {
        float rd = m.g / max(m.r, 1e-12);
        vec3 p = ray * rd, w = u_c2w * p;
        vec3 n = u_c2w * cross(slope(px, ivec2(3, 0), p), slope(px, ivec2(0, 3), p));
        n = dot(n, n) > 1e-9 ? normalize(n) : vec3(0.0, 1.0, 0.0);
        if (n.y < 0.0) n = -n;
        if (n.y < 0.7) n = vec3(0.0, 1.0, 0.0);
        // open to the sky?
        float open = 0.0;
        const vec2 kAround[5] = vec2[5](vec2(0.0), vec2(220.0, 80.0), vec2(-80.0, 220.0), vec2(-220.0, -80.0), vec2(80.0, -220.0));
        for (int i = 0; i < 5; ++i) open += roof(w.xz + kAround[i]) > w.y + 300.0 ? 0.0 : 0.2;
        // (the grass beside the road is part of its pieces: it takes the water in)
        vec3 paint = 0.5 * (c.rgb + textureLod(u_color, gl_FragCoord.xy / u_size, 1.0).rgb);
        float grass = smoothstep(1.06, 1.22, (paint.g + 0.004) / (max(paint.r, paint.b) + 0.004));
        float wet = min(u_rain, 1.0) * open;
        vec2 x = w.xz + u_ground;
        float pools = noise(x, 1024.0) * 0.55 + noise(x, 512.0) * 0.3 + noise(x, 128.0) * 0.15;
        float puddle = smoothstep(0.55, 0.7, pools) * smoothstep(0.985, 0.998, n.y);
        float near = 1.0 - smoothstep(900.0, 3600.0, rd);
        vec2 lean = (vec2(noise(x, 16.0), noise(x + 777.0, 16.0)) - 0.5) * mix(0.036, 0.01, puddle) * near;
        lean += (rings(x, 64.0, 0.0) + rings(x, 32.0, 0.5)) * mix(0.02, 0.07, puddle) * (1.0 - smoothstep(500.0, 2200.0, rd));
        vec3 v = normalize(w), nl = normalize(n + vec3(lean.x, 0.0, lean.y));
        vec3 rw = reflect(v, nl);
        vec3 r = rw * u_c2w;  // (world -> camera)
        // along the reflected ray, in steps that grow, until it is behind something
        float jitter = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
        float t0 = 0.0, step = 14.0 + rd * 0.012, t1 = step * (0.6 + 0.6 * jitter), found = 0.0;
        vec2 at = vec2(0.0), passed = vec2(-1.0);
        for (int i = 0; i < 26; ++i) {
            vec3 q = p + r * t1;
            if (q.z > -30.0) break;
            at = u_proj.xy - q.xy * u_proj.zw / -q.z;
            if (any(lessThan(at, vec2(0.0))) || any(greaterThanEqual(at, u_size))) break;
            float sd = dist_of(texelFetch(u_depth, ivec2(at), 0).r);
            if (-q.z > sd + 2.0 + rd * 0.001) {
                if (-q.z - sd > (t1 - t0) * 1.5 + 120.0) {  // (well behind it: past it)
                    if (passed.x < 0.0) passed = at;
                    t0 = t1; step *= 1.3; t1 += step;
                    continue;
                }
                for (int k = 0; k < 5; ++k) {
                    float tm = 0.5 * (t0 + t1);
                    vec3 qm = p + r * tm;
                    vec2 am = u_proj.xy - qm.xy * u_proj.zw / -qm.z;
                    if (-qm.z > dist_of(texelFetch(u_depth, ivec2(am), 0).r)) t1 = tm, at = am;
                    else t0 = tm;
                }
                found = 1.0;
                break;
            }
            t0 = t1;
            step *= 1.3;
            t1 += step;
        }
        // (nothing met after passing behind something: more likely that than the sky, which would sparkle there)
        if (found == 0.0 && passed.x >= 0.0) at = passed, found = 0.75;
        vec3 env = sky_towards(rw);
        if (found > 0.0) {
            // smeared up and down, the more the further off what it shows is
            float smear = u_proj.w * mix(0.16, 0.035, puddle) * t1 / (rd + t1);
            smear = min(smear, u_size.y * 0.12);
            float lod = clamp(log2(max(smear * 0.4, 2.0)), 1.0, 5.0);
            vec3 sum = vec3(0.0);
            float all = 0.0;
            for (int i = -3; i <= 3; ++i) {
                float f = float(i) / 3.0, g = exp(-f * f * 2.0);
                sum += textureLod(u_color, (at + vec2(0.0, f * smear)) / u_size, lod).rgb * g;
                all += g;
            }
            vec2 e = min(at, u_size - at) / u_size;
            env = mix(env, sum / all, found * smoothstep(0.0, 0.06, min(e.x, e.y)));
        }
        float facing = clamp(dot(-v, n), 0.0, 1.0);
        float mirror = (0.02 + 0.98 * pow(1.0 - facing, 5.0)) * mix(0.5, 0.9, puddle) * wet * (1.0 - grass);
        vec3 road = c.rgb * mix(1.0, mix(mix(0.8, 0.64, puddle), 0.85, grass), wet);
        c.rgb = mix(c.rgb, mix(road, env, mirror), clamp(m.g, 0.0, 1.0));
    }
    if (d < 1e8) {
        c.rgb = mix(c.rgb, haze(), (1.0 - exp(-d / 60000.0)) * 0.75 * min(u_rain, 1.0));
    }
    o_color = c;
}
)";

// The falling drops: streaks as long as they move past the camera while its shutter is open. They
// fill two boxes about the eye (a near one and a larger, thinner one) that they leave on one side to
// come in again on the other.
constexpr const char* kDropsVs = R"(
uniform vec3 u_box[2], u_move[2], u_mid[2];  // their sizes, how far the drops have moved in them, their middles
uniform int u_near;                          // how many of the drops are in the first
uniform vec3 u_streak;                       // how far a drop moves past the eye in a picture
out vec3 v_drop;  // across, how strong, how far
void main() {
    gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
    v_drop = vec3(0.0);
    int i = gl_VertexID / 6, k = gl_VertexID % 6, b = i < u_near ? 0 : 1;
    vec3 box = u_box[b];
    vec3 p = mod(hash3(ivec3(i, 7, b)) * box + u_move[b] - u_mid[b], box) - box * 0.5;
    vec3 off = abs(p) / box;
    float fade = 1.0 - smoothstep(0.38, 0.5, max(off.x, max(off.y, off.z)));
    p += u_mid[b];
    if (roof(p.xz) > p.y) return;
    vec3 q0 = p * u_c2w, q1 = (p - u_streak) * u_c2w;
    float d0 = -q0.z, d1 = -q1.z;
    if (min(d0, d1) < 80.0) return;
    vec2 s0 = u_proj.xy - q0.xy * u_proj.zw / d0, s1 = u_proj.xy - q1.xy * u_proj.zw / d1;
    vec2 along = s1 - s0;
    float len = length(along);
    along = len > 1e-3 ? along / len : vec2(0.0, -1.0);
    bool end = k == 1 || k == 3 || k == 5, side = k == 2 || k == 3 || k == 4;
    float d = end ? d1 : d0;
    float real = u_proj.w * (b == 0 ? 1.1 : 1.8) / d, least = u_size.y / 1500.0, wide = max(real, least);
    vec2 s = (end ? s1 : s0) + vec2(-along.y, along.x) * (side ? wide : -wide);
    gl_Position = vec4(s / u_size * 2.0 - 1.0, 0.0, 1.0);
    v_drop = vec3(side ? 1.0 : -1.0, fade * min(real / wide, 1.0) * smoothstep(150.0, 700.0, d0) * clamp(60.0 / length(u_streak), 0.4, 1.0) * (0.35 + 0.65 * hash3(ivec3(i, 13, b)).x), d);
}
)";
constexpr const char* kDropsFs = R"(
uniform vec3 u_light;
in vec3 v_drop;
out vec4 o_color;
void main() {
    if (v_drop.z > dist_of(texelFetch(u_depth, ivec2(gl_FragCoord.xy), 0).r)) discard;
    float a = v_drop.y * (1.0 - v_drop.x * v_drop.x) * 0.6;
    o_color = vec4(u_light * a, a);
}
)";

// Splashes where drops hit the track near the camera (its height from the picture from above).
constexpr const char* kSplashVs = R"(
uniform vec2 u_box, u_move, u_mid;
uniform float u_time;  // in splashes' lives (wrapped at 4096)
out vec4 v_splash;     // across, up, age, how far
void main() {
    gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
    v_splash = vec4(0.0);
    int i = gl_VertexID / 6, k = gl_VertexID % 6;
    float t = u_time + hash3(ivec3(i, 1, 9)).x;
    vec3 h = hash3(ivec3(i, int(mod(floor(t), 4096.0)), 11));
    float age = fract(t);
    vec2 xz = mod(h.xy * u_box + u_move - u_mid, u_box) - u_box * 0.5 + u_mid;
    float y = roof(xz);
    if (y < -5000.0) return;
    vec3 q = vec3(xz.x, y, xz.y) * u_c2w;
    float d = -q.z;
    if (d < 120.0) return;
    vec2 corner = vec2(k == 1 || k == 3 || k == 5 ? 1.0 : -1.0, k == 2 || k == 3 || k == 4 ? 1.0 : -0.3);
    float big = mix(9.0, 24.0, h.z * h.z) * (0.4 + 0.6 * sqrt(age));
    vec2 s = u_proj.xy - q.xy * u_proj.zw / d + vec2(corner.x, -corner.y) * big * u_proj.zw / d;
    gl_Position = vec4(s / u_size * 2.0 - 1.0, 0.0, 1.0);
    v_splash = vec4(corner, age, d);
}
)";
constexpr const char* kSplashFs = R"(
uniform vec3 u_light;
uniform float u_strong;
in vec4 v_splash;
out vec4 o_color;
void main() {
    if (v_splash.w > dist_of(texelFetch(u_depth, ivec2(gl_FragCoord.xy), 0).r) * 1.01 + 25.0) discard;
    // a little burst of water, wider at the top, on a flat ring of light
    float x = v_splash.x, y = v_splash.y, w = 0.1 + 0.4 * max(y, 0.0);
    float burst = exp(-x * x / (w * w)) * smoothstep(-0.1, 0.05, y) * (1.0 - smoothstep(0.15, 0.95, y));
    float ring = (length(vec2(x, y * 3.6)) - 0.75) / 0.2;
    float a = (burst * 0.8 + exp(-ring * ring) * 0.2) * (1.0 - v_splash.z) * u_strong * (1.0 - smoothstep(1500.0, 3200.0, v_splash.w));
    o_color = vec4(u_light * a, a);
}
)";

// The spray behind the cars: soft puffs left where each car was, spreading as they fall behind.
constexpr const char* kSprayVs = R"(
uniform vec4 u_car[16];    // where, how much
uniform vec3 u_going[16];  // how fast, units a second
uniform float u_time;      // in puffs' lives (wrapped)
out vec4 v_puff;           // across, up, how strong, how far
void main() {
    gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
    v_puff = vec4(0.0);
    int i = gl_VertexID / 6, k = gl_VertexID % 6, car = i / 48;
    vec4 at = u_car[car];
    float t = u_time + hash3(ivec3(i, 3, 5)).x, age = fract(t);
    vec3 h = hash3(ivec3(i, int(mod(floor(t), 4096.0)), 21)) - 0.5, v = u_going[car];
    v *= min(1.0, 7000.0 / max(length(v), 1.0));  // (dragged along behind a fast one)
    if (at.w <= 0.0 || roof(at.xz) > at.y + 250.0) return;
    vec3 way = normalize(v);
    // (from the back wheels, about 1.5 m behind the middle and 0.8 m to each side)
    vec3 p = at.xyz - way * 320.0 - v * age * 0.55;
    p += vec3(way.z, 0.0, -way.x) * ((i % 2 == 0 ? 160.0 : -160.0) + h.x * (90.0 + 420.0 * age)) + vec3(0.0, 25.0 + 200.0 * age * (0.6 + h.y), 0.0);
    vec3 q = p * u_c2w;
    float d = -q.z;
    if (d < 60.0) return;
    vec2 corner = vec2(k == 1 || k == 3 || k == 5 ? 1.0 : -1.0, k == 2 || k == 3 || k == 4 ? 1.0 : -1.0);
    float big = mix(50.0, 270.0, sqrt(age)) * (1.0 + h.z);
    vec2 s = u_proj.xy - q.xy * u_proj.zw / d + corner * big * u_proj.zw / d;
    gl_Position = vec4(s / u_size * 2.0 - 1.0, 0.0, 1.0);
    v_puff = vec4(corner, at.w * (1.0 - age) * (1.0 - age) * smoothstep(0.0, 0.06, age) * smoothstep(150.0, 1100.0, d), d);
}
)";
constexpr const char* kSprayFs = R"(
uniform vec3 u_light;
in vec4 v_puff;
out vec4 o_color;
void main() {
    float behind = dist_of(texelFetch(u_depth, ivec2(gl_FragCoord.xy), 0).r) - v_puff.w;
    float r2 = dot(v_puff.xy, v_puff.xy);
    if (r2 >= 1.0) discard;
    float a = (1.0 - r2) * (1.0 - r2) * v_puff.z * 0.26 * clamp(behind / 150.0 + 0.5, 0.0, 1.0);
    o_color = vec4(u_light * a, a);
}
)";

// Drops on the glass in front of the camera: small ones that sit and dry, larger ones that run
// (down when slow, up and away with the wind at speed, outwards in a bend), the picture bent in
// each; and in the cockpit the wipers, which take them away.
constexpr const char* kLensFs = R"(
uniform sampler2D u_color;
uniform float u_time, u_amount;  // seconds; how many show
uniform vec4 u_slide;   // how far the running drops have gone down (less: up) and to the right; which way (1 down, -1 up, less when slow); how fast
uniform float u_lean;   // how far to the right they go for each step up or down
uniform vec3 u_wipe;    // the wipers: seconds into this round, how long there and back takes, how long the round before was (0: no wipers)
out vec4 o_color;
// The wipers (heights of the picture, from its top left): where they turn, behind the dashboard, how
// long they are and how far they go from lying to the right.
const float kFar = 1.95;
float arm_long() { return min(0.63, 0.40 * u_size.x / u_size.y); }
vec2 pivot(int i) { return vec2(u_size.x / u_size.y * (i == 0 ? 0.17 : 0.60), 0.69); }
// How long ago a wiper went over a place (seconds).
float wiped(vec2 p) {
    float since = 1e4;
    if (u_wipe.y <= 0.0) return since;
    for (int i = 0; i < 2; ++i) {
        vec2 q = p - pivot(i);
        float r = length(q) / arm_long(), a = atan(-q.y, q.x) / kFar;
        if (r < 0.28 || r > 1.0 || a < 0.0 || a > 1.0) continue;
        float there = u_wipe.y * acos(1.0 - 2.0 * a) / 6.2831853, back = u_wipe.y - there;
        since = min(since, u_wipe.x >= back ? u_wipe.x - back : u_wipe.x >= there ? u_wipe.x - there : u_wipe.x + u_wipe.z - back);
    }
    return since;
}
float segment(vec2 p, vec2 a, vec2 b, float wa, float wb) {
    vec2 d = b - a;
    float t = clamp(dot(p - a, d) / dot(d, d), 0.0, 1.0);
    return length(p - a - d * t) - mix(wa, wb, t);
}
// Each: where in the drop (its rim at length 1), how much of it there is, and its size on the picture.
struct Drop { vec2 at; float much, size; };
void over(inout Drop a, Drop b) { if (b.much > a.much) a = b; }
Drop drop_at(vec2 q, float r, float much, float size) {
    vec2 n = q / r;
    float d = length(n);
    return Drop(n, much * (1.0 - smoothstep(0.86, 1.0, d)), r / size);
}
const Drop kNone = Drop(vec2(0.0), 0.0, 0.0);
const float kStill = 0.5, kRun = 0.625;  // (how many lives a second; u_time wraps at 512 of an eighth)
Drop still(vec2 at, vec2 from, float size, int layer, float many) {
    vec2 p = (at + from) * size;
    ivec2 i = ivec2(floor(p));
    vec3 h = hash3(ivec3(i, layer));
    float t = u_time * kStill + h.z;
    vec3 g = hash3(ivec3(i, layer + 100 + int(mod(floor(t), 512.0))));
    if (g.z > u_amount * many) return kNone;
    vec2 q = fract(p) - (0.3 + 0.4 * g.xy);
    float r = 0.07 + 0.16 * h.x * h.y, age = fract(t);
    if (dot(q, q) > 0.09 || dot(q, q) > 2.2 * r * r) return kNone;
    if (age > wiped(at - q / size) * kStill) return kNone;  // (it was there when the wiper came by)
    q.y *= 0.86;
    r *= 1.0 + 0.08 * sin(2.0 * atan(q.y, q.x) + h.z * 40.0) + 0.05 * sin(3.0 * atan(q.y, q.x) + h.x * 40.0);  // (not quite round)
    // (a drop dries by getting smaller)
    r *= smoothstep(0.0, 0.03, age) * (1.0 - 0.6 * smoothstep(0.4, 1.0, age));
    return drop_at(q, max(r, 1e-4), 1.0 - smoothstep(0.85, 1.0, age), size);
}
const float kLong = 0.28;  // (a lane's width over the length each of its drops has to itself)
Drop running(vec2 at, vec2 from, float size, int layer) {
    vec2 p = at + from;
    // (all the lanes go sideways together, so that a drop keeps its way when the bend changes; the
    // trails reach over into the next ones)
    float x = p.x * size - u_slide.y / kLong;
    int mid = int(floor(x));
    Drop d = kNone;
    for (int col = mid - 2; col <= mid + 2; ++col) {
        vec3 h = hash3(ivec3(col, 3, layer));
        float fast = 0.75 + 0.5 * h.x, y = p.y * size * kLong - u_slide.x * fast + h.y * 9.0;
        int row = int(floor(y));
        float t = u_time * kRun + h.z + float(row) * 0.381966, age = fract(t);
        vec3 g = hash3(ivec3(col, row, layer + 50 + 64 * int(mod(floor(t), 512.0))));
        if (g.x > u_amount * 0.5) continue;
        float wander = 0.5 + (g.y - 0.5) * 0.4 + 0.07 * sin(p.y * 32.0 + h.z * 40.0);
        vec2 q = vec2(x - float(col) - wander, (fract(y) - 0.5) / kLong);
        float trail = q.x + u_lean / fast * abs(q.y);
        bool in_drop = dot(q, vec2(q.x, q.y * 0.64)) < 0.03;
        if (!in_drop && abs(trail) >= 0.07) continue;
        float r = (0.09 + 0.08 * g.z) * smoothstep(0.0, 0.08, age) * (1.0 - smoothstep(0.8, 1.0, age)), back = -u_slide.z * q.y;
        if (in_drop && age <= wiped(at - q / size) * kRun) over(d, drop_at(vec2(q.x, q.y * 0.8), max(r, 1e-4), 1.0, size));
        // (beads left on the way it came, smaller the longer ago)
        float left = smoothstep(r, r + 0.1, back) * (1.0 - smoothstep(0.4, 1.4, back)) * abs(u_slide.z) * smoothstep(0.0, 0.08, age) * (1.0 - smoothstep(0.8, 1.0, age));
        if (left > 0.05) {
            vec2 b = vec2(trail, (fract(p.y * size * 1.7 + h.x) - 0.5) / 1.7);
            if (abs(trail) < 0.07 && abs(q.y) * kLong < wiped(at) * u_slide.w * fast) over(d, drop_at(b, 0.06 * left, 1.0, size));
        }
    }
    return d;
}
void main() {
    vec2 p = gl_FragCoord.xy / u_size.y;
    vec4 c = texelFetch(u_color, ivec2(gl_FragCoord.xy), 0);
    float since = wiped(p);
    if (since < 1.0) {
        // (the film a blade leaves behind, in streaks along its way, gone in a moment)
        float r = min(length(p - pivot(0)), length(p - pivot(1)));
        float streak = 0.55 + 0.25 * sin(r * 210.0) + 0.2 * sin(r * 487.0 + 1.0);
        vec3 soft = textureLod(u_color, gl_FragCoord.xy / u_size, 3.0).rgb;
        c.rgb = mix(c.rgb, soft * 1.05 + 0.015, 0.55 * streak * exp(-since * 9.0));
    }
    Drop d = still(p, vec2(0.0), 24.0, 1, 0.36);
    over(d, still(p, vec2(3.7), 15.7, 2, 0.42));
    over(d, running(p, vec2(0.0), 12.9, 3));
    over(d, running(p, vec2(0.37), 18.0, 4));
    if (d.much > 0.0) {
        // a wide view of what is ahead, small and the wrong way up, bent the most at the rim
        float r2 = min(dot(d.at, d.at), 1.0);
        vec2 off = -d.at * (d.size * 2.0 + 0.1 * r2 + 0.03);
        vec3 bent = textureLod(u_color, clamp(gl_FragCoord.xy / u_size + off * vec2(u_size.y / u_size.x, 1.0), 0.002, 0.998), 2.0).rgb;
        bent *= mix(1.08, 0.62, r2 * r2);                                     // (darker at the rim)
        vec2 s = d.at - vec2(-0.35, -0.4);
        bent += vec3(0.8, 0.86, 0.92) * 0.22 * exp(-dot(s, s) * 14.0);        // (the sky's light in it)
        c.rgb = mix(c.rgb, bent, d.much * 0.92);
    }
    if (u_wipe.y > 0.0) {
        float a = u_wipe.x < u_wipe.y ? kFar * (0.5 - 0.5 * cos(6.2831853 * u_wipe.x / u_wipe.y)) : 0.0, px = 1.0 / u_size.y, len = arm_long();
        vec2 along = vec2(cos(a), -sin(a)), side = vec2(-along.y, along.x);
        for (int i = 0; i < 2; ++i) {
            vec2 q = p - pivot(i);
            // the rubber with its steel back, the arm that holds it in the middle, the joint
            float blade = segment(q, along * len * 0.28, along * len, 0.0045, 0.0035), back = segment(q + side * 0.006, along * len * 0.34, along * len * 0.95, 0.003, 0.002);
            float arm = segment(q, side * -0.012, along * len * 0.64 - side * 0.008, 0.0085, 0.0045), joint = segment(q, along * len * 0.60 - side * 0.006, along * len * 0.68 - side * 0.006, 0.008, 0.007);
            float all = min(min(blade, back), min(arm, joint));
            if (all > 0.02) continue;
            c.rgb *= 1.0 - 0.35 * (1.0 - smoothstep(0.0, 0.012, all));  // (its shade on the wet glass)
            vec3 dark = mix(vec3(0.035, 0.037, 0.042), vec3(0.11, 0.115, 0.125), smoothstep(px, -px, min(arm, joint)));
            float ridge = abs(dot(q, side) + 0.0085);                   // (light along the arm's back)
            dark += vec3(0.16, 0.17, 0.19) * (1.0 - smoothstep(0.0, 0.0022, ridge)) * smoothstep(px, -px, arm);
            c.rgb = mix(c.rgb, dark, smoothstep(px * 0.75, -px * 0.75, all));
        }
    }
    o_color = c;
}
)";

} // namespace scr::video
