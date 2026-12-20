// (ours) Baked light for the track mesh: see light_bake.h.

#include "core/light_bake.h"

#include "core/track.h"
#include "core/worker_pool.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <thread>
#include <unordered_map>

namespace scr {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr int kPad = 1;             // texels round each patch (the filter reads a little past the edge)
constexpr int kMaxSide = 1024;      // a patch's side at most (bigger faces: bigger texels)
constexpr double kTargetTexels = 3.0e6;
constexpr int kSkyRays = 40, kLampRays = 16, kBounceRays = 32;
constexpr double kAlbedo = 0.45;    // (what the light bounces off: as grey as the track mostly is)
constexpr double kBounceReach = 8000.0, kSkyReach = 60000.0;

struct V3 {
    double x = 0, y = 0, z = 0;
};
inline V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V3 operator*(V3 a, double s) { return {a.x * s, a.y * s, a.z * s}; }
inline double dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline double len(V3 a) { return std::sqrt(dot(a, a)); }
inline V3 norm(V3 a) {
    const double l = len(a);
    return l > 1e-12 ? a * (1.0 / l) : V3{0, 1, 0};
}
inline V3 v3(const double* p) { return {p[0], p[1], p[2]}; }

inline uint32_t hash32(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352dU;
    x ^= x >> 15;
    x *= 0x846ca68bU;
    x ^= x >> 16;
    return x;
}
inline double rand01(uint32_t h) { return (h >> 8) * (1.0 / 16777216.0); }

// two ways along the plane of n
inline void basis(V3 n, V3& t, V3& b) {
    t = norm(std::abs(n.x) < 0.9 ? cross(n, V3{1, 0, 0}) : cross(n, V3{0, 1, 0}));
    b = cross(n, t);
}
// the i-th of n ways about n (cosine weighted), shifted by (sx, sy) (0..1)
inline V3 cosine_dir(V3 n, int i, int count, double sx, double sy) {
    double u1 = (i + sx) / count, u2 = std::fmod(i * 0.6180339887498949 + sy, 1.0);
    const double r = std::sqrt(u1), phi = 2.0 * kPi * u2;
    V3 t, b;
    basis(n, t, b);
    return t * (r * std::cos(phi)) + b * (r * std::sin(phi)) + n * std::sqrt(std::max(0.0, 1.0 - u1));
}

// ---- the triangles, and a bounding volume hierarchy of them for the rays ----
struct Tri {
    float a[3], e1[3], e2[3];
};
struct Node {
    float lo[3], hi[3];
    int first, count;  // count 0: an inner node, first its second child (its first: the next node)
    int axis;          // (inner) the axis it was split along
};

class Rays {
public:
    Rays(std::vector<Tri> tris, V3 origin) : tris_(std::move(tris)), origin_(origin) {
        order_.resize(tris_.size());
        for (size_t i = 0; i < order_.size(); ++i) order_[i] = int(i);
        lo_.resize(tris_.size());
        hi_.resize(tris_.size());
        mid_.resize(tris_.size());
        for (size_t i = 0; i < tris_.size(); ++i) {
            const Tri& t = tris_[i];
            for (int c = 0; c < 3; ++c) {
                const float p0 = t.a[c], p1 = t.a[c] + t.e1[c], p2 = t.a[c] + t.e2[c];
                lo_[i][c] = std::min({p0, p1, p2});
                hi_[i][c] = std::max({p0, p1, p2});
                mid_[i][c] = 0.5f * (lo_[i][c] + hi_[i][c]);
            }
        }
        if (!tris_.empty()) {
            nodes_.reserve(tris_.size() * 2);
            build(0, int(tris_.size()));
        }
        std::vector<Tri> sorted(tris_.size());
        for (size_t i = 0; i < order_.size(); ++i) sorted[i] = tris_[size_t(order_[i])];
        tris_ = std::move(sorted);
        lo_.clear(), hi_.clear(), mid_.clear();
    }
    // the original index of a triangle hit (closest), -1: none; t, and where on it (u, v)
    int closest(V3 o, V3 d, double tmax, double& t_hit, double& u_hit, double& v_hit) const {
        int hit = -1;
        float best = float(tmax);
        trace(o, d, best, [&](int i, float t, float u, float v) {
            if (see_through && see_through(order_[size_t(i)], u, v)) return -1;
            best = t;
            hit = i;
            u_hit = u, v_hit = v;
            return 0;
        });
        t_hit = best;
        return hit < 0 ? -1 : order_[size_t(hit)];
    }
    // (skip: a triangle (its original index) that does not count)
    // (tmin: nearer hits not counted either)
    bool blocked(V3 o, V3 d, double tmax, int skip = -1, double tmin = 0.0) const {
        float best = float(tmax);
        bool any = false;
        trace(o, d, best, [&](int i, float t, float u, float v) {
            if (order_[size_t(i)] == skip || t < tmin) return -1;
            if (see_through && see_through(order_[size_t(i)], u, v)) return -1;
            any = true;
            return 1;
        });
        return any;
    }
    // (ours) a hit where the triangle (its original index) is a hole, at (u, v): not counted
    std::function<bool(int, float, float)> see_through;

private:
    int build(int from, int to) {
        const int me = int(nodes_.size());
        nodes_.push_back({});
        float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f}, clo[3] = {1e30f, 1e30f, 1e30f}, chi[3] = {-1e30f, -1e30f, -1e30f};
        for (int i = from; i < to; ++i) {
            const int k = order_[size_t(i)];
            for (int c = 0; c < 3; ++c) {
                lo[c] = std::min(lo[c], lo_[size_t(k)][c]);
                hi[c] = std::max(hi[c], hi_[size_t(k)][c]);
                clo[c] = std::min(clo[c], mid_[size_t(k)][c]);
                chi[c] = std::max(chi[c], mid_[size_t(k)][c]);
            }
        }
        for (int c = 0; c < 3; ++c) nodes_[size_t(me)].lo[c] = lo[c], nodes_[size_t(me)].hi[c] = hi[c];
        const int n = to - from;
        if (n <= 4) {
            nodes_[size_t(me)].first = from;
            nodes_[size_t(me)].count = n;
            return me;
        }
        // binned surface area heuristic
        constexpr int kBins = 12;
        int best_axis = -1, best_split = 0;
        double best_cost = 1e300;
        for (int c = 0; c < 3; ++c) {
            const float ext = chi[c] - clo[c];
            if (ext <= 0) continue;
            struct Bin {
                float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
                int n = 0;
            } bins[kBins];
            for (int i = from; i < to; ++i) {
                const int k = order_[size_t(i)];
                int b = int((mid_[size_t(k)][c] - clo[c]) / ext * kBins);
                b = std::clamp(b, 0, kBins - 1);
                ++bins[b].n;
                for (int q = 0; q < 3; ++q) {
                    bins[b].lo[q] = std::min(bins[b].lo[q], lo_[size_t(k)][q]);
                    bins[b].hi[q] = std::max(bins[b].hi[q], hi_[size_t(k)][q]);
                }
            }
            const auto area = [](const float* l, const float* h) {
                const double x = std::max(0.0f, h[0] - l[0]), y = std::max(0.0f, h[1] - l[1]), z = std::max(0.0f, h[2] - l[2]);
                return x * y + y * z + z * x;
            };
            double right_area[kBins]{};
            int right_n[kBins]{};
            float rl[3] = {1e30f, 1e30f, 1e30f}, rh[3] = {-1e30f, -1e30f, -1e30f};
            int rn = 0;
            for (int b = kBins - 1; b > 0; --b) {
                rn += bins[b].n;
                for (int q = 0; q < 3; ++q) rl[q] = std::min(rl[q], bins[b].lo[q]), rh[q] = std::max(rh[q], bins[b].hi[q]);
                right_area[b] = area(rl, rh);
                right_n[b] = rn;
            }
            float ll[3] = {1e30f, 1e30f, 1e30f}, lh[3] = {-1e30f, -1e30f, -1e30f};
            int ln = 0;
            for (int b = 0; b < kBins - 1; ++b) {
                ln += bins[b].n;
                for (int q = 0; q < 3; ++q) ll[q] = std::min(ll[q], bins[b].lo[q]), lh[q] = std::max(lh[q], bins[b].hi[q]);
                if (ln == 0 || right_n[b + 1] == 0) continue;
                const double cost = area(ll, lh) * ln + right_area[b + 1] * right_n[b + 1];
                if (cost < best_cost) best_cost = cost, best_axis = c, best_split = b;
            }
        }
        int mid = from + n / 2;
        if (best_axis >= 0) {
            const int c = best_axis;
            const float ext = chi[c] - clo[c];
            const auto it = std::partition(order_.begin() + from, order_.begin() + to, [&](int k) {
                const int b = std::clamp(int((mid_[size_t(k)][c] - clo[c]) / ext * kBins), 0, kBins - 1);
                return b <= best_split;
            });
            mid = int(it - order_.begin());
            if (mid == from || mid == to) mid = from + n / 2;
        } else {
            nodes_[size_t(me)].first = from;
            nodes_[size_t(me)].count = n;
            return me;
        }
        build(from, mid);
        const int second = build(mid, to);
        nodes_[size_t(me)].first = second;
        nodes_[size_t(me)].count = 0;
        nodes_[size_t(me)].axis = best_axis;
        return me;
    }
    template <typename Hit>
    void trace(V3 ow, V3 dw, float& tmax, Hit&& on_hit) const {
        if (nodes_.empty()) return;
        const float o[3] = {float(ow.x - origin_.x), float(ow.y - origin_.y), float(ow.z - origin_.z)};
        const float d[3] = {float(dw.x), float(dw.y), float(dw.z)};
        float inv[3];
        for (int c = 0; c < 3; ++c) inv[c] = std::abs(d[c]) > 1e-12f ? 1.0f / d[c] : (d[c] < 0 ? -1e30f : 1e30f);
        int stack[96];
        int sp = 0;
        stack[sp++] = 0;
        while (sp > 0) {
            const Node& nd = nodes_[size_t(stack[--sp])];
            float t0 = 0.0f, t1 = tmax;
            bool miss = false;
            for (int c = 0; c < 3 && !miss; ++c) {
                float a = (nd.lo[c] - o[c]) * inv[c], b = (nd.hi[c] - o[c]) * inv[c];
                if (a > b) std::swap(a, b);
                t0 = std::max(t0, a);
                t1 = std::min(t1, b);
                miss = t0 > t1;
            }
            if (miss) continue;
            if (nd.count == 0) {
                const int self = int(&nd - nodes_.data());
                if (sp + 2 > 96) continue;
                // (the nearer child first)
                if (d[nd.axis] >= 0.0f) {
                    stack[sp++] = nd.first;
                    stack[sp++] = self + 1;
                } else {
                    stack[sp++] = self + 1;
                    stack[sp++] = nd.first;
                }
                continue;
            }
            for (int i = nd.first; i < nd.first + nd.count; ++i) {
                const Tri& t = tris_[size_t(i)];
                // Moller-Trumbore, either side
                const float p[3] = {d[1] * t.e2[2] - d[2] * t.e2[1], d[2] * t.e2[0] - d[0] * t.e2[2], d[0] * t.e2[1] - d[1] * t.e2[0]};
                const float det = t.e1[0] * p[0] + t.e1[1] * p[1] + t.e1[2] * p[2];
                if (std::abs(det) < 1e-9f) continue;
                const float id = 1.0f / det;
                const float s[3] = {o[0] - t.a[0], o[1] - t.a[1], o[2] - t.a[2]};
                const float u = (s[0] * p[0] + s[1] * p[1] + s[2] * p[2]) * id;
                if (u < 0.0f || u > 1.0f) continue;
                const float q[3] = {s[1] * t.e1[2] - s[2] * t.e1[1], s[2] * t.e1[0] - s[0] * t.e1[2], s[0] * t.e1[1] - s[1] * t.e1[0]};
                const float v = (d[0] * q[0] + d[1] * q[1] + d[2] * q[2]) * id;
                if (v < 0.0f || u + v > 1.0f) continue;
                const float th = (t.e2[0] * q[0] + t.e2[1] * q[1] + t.e2[2] * q[2]) * id;
                if (th <= 0.25f || th >= tmax) continue;
                const int r = on_hit(i, th, u, v);  // (1: enough, 0: the nearest so far, -1: not counted)
                if (r < 0) continue;
                tmax = th;
                if (r > 0) return;
            }
        }
    }

    std::vector<Tri> tris_;
    V3 origin_;
    std::vector<int> order_;
    std::vector<Node> nodes_;
    std::vector<std::array<float, 3>> lo_, hi_, mid_;
};

// ---- the track's triangles ----
struct Patch {
    V3 a, b, c, n;  // n: its outside
    V3 sn[3];       // its corners' smooth normals (with the faces round them that face about the same way)
    int mode = 0, bits = 0;
    bool occludes = false;
    int cutout = -1;  // (ours) its material's BakeCutout: solid only there
    float uv[6]{};    // (and its corners' texture coordinates, texels)
    // its patch: corner, ways (unit), texel, size, where in the lightmap
    V3 o, u, v;
    double texel = 0;
    int w = 0, h = 0, x = 0, y = 0;
    bool charted = false;
    std::vector<int> lamps;  // those that reach it
    bool fine = false;       // (ours) near what a live lamp lights: its texels no coarser than it is
    std::vector<int> live;   // (ours) and those of them lit by the renderer (BakeLamp::live)
    bool bounce = false;     // light from the lamps off what is round it
};

// the light of a lit rectangle (form factor, cut at the surface's horizon): p's plane by n
double rect_light(V3 p, V3 n, const BakeLamp& l) {
    const V3 c = v3(l.c), a1 = v3(l.a1), a2 = v3(l.a2);
    const V3 d = c - p;
    if (dot(cross(a1, a2), d) >= 0.0) return 0.0;  // behind it
    const V3 q[4] = {d - a1 - a2, d + a1 - a2, d + a1 + a2, d - a1 + a2};
    V3 poly[5];
    int np = 0;
    for (int e = 0; e < 4; ++e) {
        const V3 a = q[e], b = q[(e + 1) & 3];
        const double da = dot(a, n), db = dot(b, n);
        if (da >= 0.0) poly[np++] = a;
        if ((da >= 0.0) != (db >= 0.0)) poly[np++] = a + (b - a) * (da / (da - db));
    }
    if (np < 3) return 0.0;
    double sum = 0.0;
    for (int e = 0; e < np; ++e) {
        const V3 a = norm(poly[e]), b = norm(poly[(e + 1) % np]);
        const double cs = std::clamp(dot(a, b), -1.0, 1.0);
        const V3 cr = cross(a, b);
        const double cl = len(cr);
        if (cl < 1e-12) continue;
        sum += std::acos(cs) * dot(cr, n) / cl;
    }
    const double dd = dot(d, d), x = dd / (l.reach * l.reach);
    if (x >= 1.0) return 0.0;
    const double win = (1.0 - x * x) * (1.0 - x * x);
    double beam = 1.0;
    if (l.focus > 0.0) {
        const V3 front = cross(a1, a2);
        beam = std::pow(std::max(-dot(front, d), 0.0) / std::max(len(front) * std::sqrt(dd), 1e-9), l.focus);
    }
    return std::abs(sum) / (2.0 * kPi) * win * beam;
}

// the nearest point of the triangle to p (Ericson)
V3 nearest_on(V3 p, V3 a, V3 b, V3 c) {
    const V3 ab = b - a, ac = c - a, ap = p - a;
    const double d1 = dot(ab, ap), d2 = dot(ac, ap);
    if (d1 <= 0 && d2 <= 0) return a;
    const V3 bp = p - b;
    const double d3 = dot(ab, bp), d4 = dot(ac, bp);
    if (d3 >= 0 && d4 <= d3) return b;
    const double vc = d1 * d4 - d3 * d2;
    if (vc <= 0 && d1 >= 0 && d3 <= 0) return a + ab * (d1 / (d1 - d3));
    const V3 cp = p - c;
    const double d5 = dot(ab, cp), d6 = dot(ac, cp);
    if (d6 >= 0 && d5 <= d6) return c;
    const double vb = d5 * d2 - d1 * d6;
    if (vb <= 0 && d2 >= 0 && d6 <= 0) return a + ac * (d2 / (d2 - d6));
    const double va = d3 * d6 - d5 * d4;
    if (va <= 0 && (d4 - d3) >= 0 && (d5 - d6) >= 0) return b + (c - b) * ((d4 - d3) / ((d4 - d3) + (d5 - d6)));
    const double den = 1.0 / (va + vb + vc);
    return a + ab * (vb * den) + ac * (vc * den);
}

} // namespace

float half_to_float(uint16_t h) {
    const uint32_t s = uint32_t(h >> 15) << 31, e = (h >> 10) & 31, m = h & 1023;
    uint32_t bits;
    if (e == 0) {
        if (m == 0) bits = s;
        else {
            float f = std::ldexp(float(m), -24);
            return s ? -f : f;
        }
    } else if (e == 31) bits = s | 0x7f800000u | (m << 13);
    else bits = s | ((e + 112) << 23) | (m << 13);
    float f;
    std::memcpy(&f, &bits, 4);
    return f;
}
uint16_t float_to_half(float f) {
    uint32_t bits;
    std::memcpy(&bits, &f, 4);
    const uint16_t s = uint16_t((bits >> 16) & 0x8000);
    const int e = int((bits >> 23) & 255) - 127 + 15;
    uint32_t m = bits & 0x7fffff;
    if (e <= 0) {
        if (e < -10) return s;
        m |= 0x800000;
        const int shift = 14 - e;
        return uint16_t(s | ((m + (1u << (shift - 1))) >> shift));
    }
    if (e >= 31) return uint16_t(s | 0x7bff);
    const uint32_t r = (uint32_t(e) << 10) + ((m + 0x1000) >> 13);
    return uint16_t(s | std::min<uint32_t>(r, 0x7bff));
}

std::vector<BakeCutout> bake_cutouts(const MaterialLibrary& lib) {
    std::vector<BakeCutout> out(lib.materials().size());
    const auto& data = lib.data();
    for (size_t i = 0; i < out.size(); ++i) {
        const Material& m = lib.materials()[i];
        if (m.type < 3 || m.type > 7 || m.width < 1 || m.height < 1 || m.width > 256 || m.height > 256) continue;
        const size_t base = m.frame_pixels.empty() ? m.pixels : m.frame_pixels[0];
        if (base + size_t(m.height - 1) * 256 + size_t(m.width) > data.size()) continue;
        BakeCutout& c = out[i];
        c.w = m.width, c.h = m.height;
        c.solid.resize(size_t(c.w) * size_t(c.h));
        for (int y = 0; y < c.h; ++y)
            for (int x = 0; x < c.w; ++x) c.solid[size_t(y) * size_t(c.w) + size_t(x)] = data[base + size_t(y) * 256 + size_t(x)] != 0;
    }
    return out;
}

uint64_t light_bake_key(const TrackMesh& mesh, const std::vector<BakeLamp>& lamps, const std::vector<BakeCutout>* cutouts) {
    uint64_t h = 1469598103934665603ull;
    const auto mix = [&](const void* p, size_t n) {
        const auto* b = static_cast<const uint8_t*>(p);
        for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 1099511628211ull;
    };
    const int version = LightBake::kVersion;
    mix(&version, sizeof version);
    mix(mesh.tris.data(), mesh.tris.size() * sizeof(float));
    mix(mesh.parts.data(), mesh.parts.size() * sizeof(float));
    for (const BakeLamp& l : lamps) {
        // (field by field: not the padding between them, which need not be the same each time)
        mix(l.c, sizeof l.c);
        mix(l.a1, sizeof l.a1);
        mix(l.a2, sizeof l.a2);
        mix(l.rgb, sizeof l.rgb);
        mix(&l.reach, sizeof l.reach);
        if (l.focus != 0.0) mix(&l.focus, sizeof l.focus);
        if (l.anim >= 0) mix(&l.anim, sizeof l.anim);
        if (l.lift != 0) mix(&l.lift, sizeof l.lift);
        if (l.live) mix("live", 4);
    }
    if (cutouts)
        for (const BakeCutout& c : *cutouts) {
            mix(&c.w, sizeof c.w);
            mix(&c.h, sizeof c.h);
            mix(c.solid.data(), c.solid.size());
        }
    return h;
}

int bake_threads_most() { return std::max(1, int(std::thread::hardware_concurrency()) - 1); }

// (a bake's threads a notch below the others: the game and the rest of the system first)
static void bake_thread_priority() {
#ifdef _WIN32
    thread_local bool lowered = false;
    if (!lowered) {
        lowered = true;
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    }
#endif
}

bool bake_lights(const TrackMesh& mesh, const std::vector<BakeLamp>& lamps, LightBake& out, int threads, const std::atomic<bool>* cancel,
                 std::atomic<int>* progress, const std::atomic<int>* busy, const std::vector<BakeCutout>* cutouts) {
    const auto stop = [&] { return cancel && cancel->load(std::memory_order_relaxed); };
    if (progress) progress->store(0);
    bool any_static = false, any_live = false;
    int anim_lamps = 0;
    for (const BakeLamp& l : lamps) {
        any_live = any_live || l.live;
        if (l.anim < 0) any_static = true;
        else anim_lamps = std::max(anim_lamps, l.anim + 1);
    }
    auto clock = std::chrono::steady_clock::now();
    const auto lap = [&](int i) {
        const auto now = std::chrono::steady_clock::now();
        out.seconds[i] = std::chrono::duration<float>(now - clock).count();
        clock = now;
    };
    const size_t nt = mesh.tri_count();
    const size_t step = size_t(TrackMesh::kTriTexels) * 4;
    std::vector<Patch> faces(nt);
    V3 lo{1e30, 1e30, 1e30}, hi{-1e30, -1e30, -1e30};
    for (size_t t = 0; t < nt; ++t) {
        const float* v = mesh.tris.data() + t * step;
        const float* o = mesh.parts.data() + size_t(v[19]) * size_t(TrackMesh::kPartTexels) * 4;
        Patch& f = faces[t];
        f.a = {o[0] + double(v[0]), o[1] + double(v[1]), o[2] + double(v[2])};
        f.b = {o[0] + double(v[4]), o[1] + double(v[5]), o[2] + double(v[6])};
        f.c = {o[0] + double(v[8]), o[1] + double(v[9]), o[2] + double(v[10])};
        f.n = norm(V3{-v[16], -v[17], -v[18]});
        f.bits = int(v[15]);
        // (folded: seen by the triangle's own side, whichever way the face's normal is)
        // (the face's normal kept: its triangles may not quite lie in one plane, and the live
        // lighting uses it too)
        if ((f.bits & TrackMesh::kFolded) && dot(f.n, cross(f.b - f.a, f.c - f.a)) < 0.0) f.n = f.n * -1.0;
        f.mode = f.bits & TrackMesh::kMode;
        // (what casts shadows: the solid faces; not the painted lines on the road, nor the see-through)
        f.occludes = (f.mode == 0 || f.mode == 2) && (f.bits & TrackMesh::kStrip) == 0;
        // (ours) and the see-through (trees, railings, signs) where they are solid
        if (f.mode == 1 && (f.bits & TrackMesh::kStrip) == 0 && cutouts) {
            const int mat = int(v[20]);
            if (mat >= 0 && size_t(mat) < cutouts->size() && (*cutouts)[size_t(mat)].w > 0) {
                f.occludes = true;
                f.cutout = mat;
                f.uv[0] = v[3], f.uv[1] = v[7], f.uv[2] = v[11], f.uv[3] = v[12], f.uv[4] = v[13], f.uv[5] = v[14];
            }
        }
        for (const V3& p : {f.a, f.b, f.c}) {
            lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
            hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
        }
    }
    // the corners' smooth normals: the lamps' light on a gently bent surface of flat faces (an
    // overpass's underside) without a step at each edge
    {
        const auto key = [](V3 p) {
            const int64_t x = int64_t(std::llround(p.x)), y = int64_t(std::llround(p.y)), z = int64_t(std::llround(p.z));
            return uint64_t(x * 73856093) ^ uint64_t(y * 19349663) ^ uint64_t(z * 83492791);
        };
        std::unordered_map<uint64_t, std::vector<int>> at;
        for (size_t t = 0; t < nt; ++t)
            if (faces[t].mode < 3)
                for (const V3& p : {faces[t].a, faces[t].b, faces[t].c}) at[key(p)].push_back(int(t));
        for (size_t t = 0; t < nt; ++t) {
            Patch& f = faces[t];
            const V3 corner[3] = {f.a, f.b, f.c};
            for (int k = 0; k < 3; ++k) {
                V3 sum{};
                const auto it = at.find(key(corner[k]));
                if (it != at.end())
                    for (int g : it->second) {
                        const Patch& o = faces[size_t(g)];
                        if (dot(o.n, f.n) < 0.8) continue;
                        const double area = len(cross(o.b - o.a, o.c - o.a));
                        sum = sum + o.n * area;
                    }
                f.sn[k] = dot(sum, sum) > 0 ? norm(sum) : f.n;
            }
        }
    }
    const V3 centre = (lo + hi) * 0.5;
    std::vector<Tri> occ;
    std::vector<int> occ_face, face_occ(nt, -1);
    for (size_t t = 0; t < nt; ++t) {
        const Patch& f = faces[t];
        if (!f.occludes) continue;
        Tri r{};
        const V3 a = f.a - centre, e1 = f.b - f.a, e2 = f.c - f.a;
        r.a[0] = float(a.x), r.a[1] = float(a.y), r.a[2] = float(a.z);
        r.e1[0] = float(e1.x), r.e1[1] = float(e1.y), r.e1[2] = float(e1.z);
        r.e2[0] = float(e2.x), r.e2[1] = float(e2.y), r.e2[2] = float(e2.z);
        occ.push_back(r);
        face_occ[t] = int(occ_face.size());
        occ_face.push_back(int(t));
    }
    Rays rays(std::move(occ), centre);
    bool any_cutout = false;
    for (const Patch& f : faces) any_cutout = any_cutout || f.cutout >= 0;
    if (any_cutout)
        rays.see_through = [&faces, &occ_face, cutouts](int i, float u, float v) {
            const Patch& f = faces[size_t(occ_face[size_t(i)])];
            if (f.cutout < 0) return false;
            const BakeCutout& c = (*cutouts)[size_t(f.cutout)];
            const float w = 1.0f - u - v;
            const float s = w * f.uv[0] + u * f.uv[2] + v * f.uv[4], t = w * f.uv[1] + u * f.uv[3] + v * f.uv[5];
            int x = int(std::floor(s)) % c.w, y = int(std::floor(t)) % c.h;
            if (x < 0) x += c.w;
            if (y < 0) y += c.h;
            return c.solid[size_t(y) * size_t(c.w) + size_t(x)] == 0;
        };
    if (stop()) return false;
    lap(0);

    // the lamps reaching each face (and those near enough for their light off what is round it)
    for (Patch& f : faces) {
        if (f.mode >= 3) continue;
        V3 flo{std::min({f.a.x, f.b.x, f.c.x}), std::min({f.a.y, f.b.y, f.c.y}), std::min({f.a.z, f.b.z, f.c.z})};
        V3 fhi{std::max({f.a.x, f.b.x, f.c.x}), std::max({f.a.y, f.b.y, f.c.y}), std::max({f.a.z, f.b.z, f.c.z})};
        for (size_t i = 0; i < lamps.size(); ++i) {
            const BakeLamp& l = lamps[i];
            const V3 c = v3(l.c);
            const V3 q{std::clamp(c.x, flo.x, fhi.x), std::clamp(c.y, flo.y, fhi.y), std::clamp(c.z, flo.z, fhi.z)};
            const double dd = dot(q - c, q - c);
            if (l.live) {
                // (its cone: out to where it gives next to nothing, and as far past it as its light off things gets)
                const V3 mid = (flo + fhi) * 0.5, front = norm(cross(v3(l.a1), v3(l.a2))), to = mid - c;
                const double r = len(fhi - flo) * 0.5, along = dot(to, front), off = len(to - front * along);
                const double cs = l.focus > 0 ? std::pow(0.002, 1.0 / l.focus) : 0.0, sn = std::sqrt(1.0 - cs * cs);
                const double past = off * cs - along * sn;  // (how far outside the cone the middle is)
                if (dd < l.reach * l.reach && past < r) f.live.push_back(int(i));
                if (dd < (l.reach + kBounceReach * 0.5) * (l.reach + kBounceReach * 0.5) && past < r + kBounceReach * 0.5) f.bounce = f.fine = true;
                continue;
            }
            if (dd < l.reach * l.reach) f.lamps.push_back(int(i));
            if (l.anim < 0 && dd < (l.reach + kBounceReach * 0.5) * (l.reach + kBounceReach * 0.5)) f.bounce = true;
        }
    }

    // the patches: each face flat on its plane, its longest edge along the first way
    double area_sum = 0;
    for (Patch& f : faces) {
        if (f.mode >= 3) continue;
        const V3 ab = f.b - f.a, bc = f.c - f.b, ca = f.a - f.c;
        const V3 cr = cross(ab, f.c - f.a);
        const double area = 0.5 * len(cr);
        if (area < 1.0) continue;
        V3 e = ab;
        if (dot(bc, bc) > dot(e, e)) e = bc;
        if (dot(ca, ca) > dot(e, e)) e = ca;
        f.u = norm(e - f.n * dot(e, f.n));
        f.v = cross(f.n, f.u);  // (the first way x the second: its front)
        f.charted = true;
        area_sum += area / (f.lamps.empty() ? f.bounce ? 4.0 : 36.0 : 1.0);
    }
    // (patches' rectangles about twice their triangles, with their borders; the texels finest
    // where the lamps light, twice as big where only their light off what is round gets, six times
    // elsewhere: the sky seen alone)
    double texel = std::max(12.0, std::sqrt(area_sum * 2.6 / kTargetTexels));
    int width = 0, height = 0;
    const double texel_first = texel;
    for (int attempt = 0; attempt < 12; ++attempt) {
        double total = 0;
        for (Patch& f : faces) {
            if (!f.charted) continue;
            double u0 = 1e30, u1 = -1e30, v0 = 1e30, v1 = -1e30;
            for (const V3& p : {f.a, f.b, f.c}) {
                const double pu = dot(p - f.a, f.u), pv = dot(p - f.a, f.v);
                u0 = std::min(u0, pu), u1 = std::max(u1, pu), v0 = std::min(v0, pv), v1 = std::max(v1, pv);
            }
            double side = texel * (f.lamps.empty() ? f.bounce ? 2.0 : 6.0 : 1.0);
            // (a few across even a narrow face, where a strong light comes off things: else the faces
            // of a wall show, each its own shade)
            if (f.fine) side = std::min(side, std::max(24.0, std::min(u1 - u0, v1 - v0) / 5.0) * (texel / texel_first));
            f.texel = std::max({side, (u1 - u0) / (kMaxSide - 2 * kPad - 1), (v1 - v0) / (kMaxSide - 2 * kPad - 1)});
            f.w = int(std::ceil((u1 - u0) / f.texel)) + 1 + 2 * kPad;
            f.h = int(std::ceil((v1 - v0) / f.texel)) + 1 + 2 * kPad;
            f.o = f.a + f.u * (u0 - kPad * f.texel) + f.v * (v0 - kPad * f.texel);
            total += double(f.w) * f.h;
        }
        width = 512;
        while (width < 8192 && double(width) * width < total * 1.1) width *= 2;
        std::vector<int> order;
        for (size_t i = 0; i < faces.size(); ++i)
            if (faces[i].charted) order.push_back(int(i));
        std::sort(order.begin(), order.end(), [&](int a, int b) {
            return faces[size_t(a)].h != faces[size_t(b)].h ? faces[size_t(a)].h > faces[size_t(b)].h : a < b;
        });
        int x = 0, y = 0, row = 0;
        for (int i : order) {
            Patch& f = faces[size_t(i)];
            if (x + f.w > width) x = 0, y += row, row = 0;
            f.x = x, f.y = y;
            x += f.w;
            row = std::max(row, f.h);
        }
        height = y + row;
        if (height <= 8192) break;
        texel *= 1.3;
    }
    height = (height + 3) & ~3;
    if (width <= 0 || height <= 0 || height > 8192) return false;

    const size_t texels = size_t(width) * size_t(height);
    std::vector<float> direct(texels * 3, 0.0f), sky(texels, 0.0f), bounce(texels * 3, 0.0f);
    std::vector<float> live(any_live ? texels * 3 : 0, 0.0f);  // (ours) BakeLamp::live: the light the bounce is of, not kept
    WorkerPool pool(threads > 0 ? threads : bake_threads_most());
    std::atomic<bool> stopped{false};
    constexpr int kChunk = 64;
    const int jobs = int((faces.size() + kChunk - 1) / kChunk);
    // (how far: the jobs of the direct light, the bounce and the smoothing done; and at most busy at
    // work at once)
    const int total_jobs = std::max(1, jobs * (any_static ? 3 : 2));
    std::atomic<int> jobs_done{0}, working{0};
    const auto paced = [&](const std::function<void(int)>& fn) {
        return [&, fn](int i) {
            bake_thread_priority();
            for (;;) {
                const int limit = busy ? busy->load(std::memory_order_relaxed) : 0;
                if (limit <= 0 || working.fetch_add(1) < limit) {
                    if (limit <= 0) working.fetch_add(1);
                    break;
                }
                working.fetch_sub(1);
                if (stop()) return;
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            fn(i);
            working.fetch_sub(1);
            const int done = jobs_done.fetch_add(1) + 1;
            if (progress) progress->store(int(int64_t(done) * 1000 / total_jobs));
        };
    };
    // (the animated lamps' light on each face: each lamp's own, its colour 1)
    struct Raw {
        int lamp;
        std::vector<float> s;
    };
    std::vector<std::vector<Raw>> raws(anim_lamps ? faces.size() : 0);
    // where a texel's light is worked out: on the face (its nearest point), a little off it
    // (sn: the smooth normal there)
    // (sn: the smooth normal there; pe: the texel's own place on the face's plane, past its
    // edges too, for the light that has no shadow: the patches of faces side by side then agree
    // at their edge, where they are read)
    const auto texel_at = [&](const Patch& f, int i, int j, V3& p, V3* sn = nullptr, V3* pe = nullptr) {
        V3 q = f.o + f.u * ((i + 0.5) * f.texel) + f.v * ((j + 0.5) * f.texel);
        const V3 pn = norm(cross(f.b - f.a, f.c - f.a));
        q = q - pn * dot(q - f.a, pn);
        if (pe) *pe = q + f.n * 1.0;
        V3 on = nearest_on(q, f.a, f.b, f.c);
        if (sn) {
            const V3 e1 = f.b - f.a, e2 = f.c - f.a, w = q - f.a;
            const double d11 = dot(e1, e1), d12 = dot(e1, e2), d22 = dot(e2, e2), w1 = dot(w, e1), w2 = dot(w, e2), den = d11 * d22 - d12 * d12;
            const double bv = den != 0 ? (d22 * w1 - d12 * w2) / den : 0.0, bw = den != 0 ? (d11 * w2 - d12 * w1) / den : 0.0;
            *sn = norm(f.sn[0] * (1.0 - bv - bw) + f.sn[1] * bv + f.sn[2] * bw);
        }
        const V3 mid = (f.a + f.b + f.c) * (1.0 / 3.0);
        const double to_mid = len(mid - on);
        if (to_mid > 1e-6) on = on + (mid - on) * (std::min(1.0, to_mid) / to_mid);  // (off the edges)
        p = on + f.n * 1.0;
    };
    // the direct light: the lamps (each seen through its shadow rays), the sky seen
    pool.run(jobs, paced([&](int job) {
        for (size_t k = size_t(job) * kChunk; k < std::min(faces.size(), size_t(job + 1) * kChunk); ++k) {
            if (stop()) {
                stopped = true;
                return;
            }
            const Patch& f = faces[k];
            if (!f.charted) continue;
            for (int j = 0; j < f.h; ++j)
                for (int i = 0; i < f.w; ++i) {
                    V3 p, sn, pe;
                    texel_at(f, i, j, p, &sn, &pe);
                    const uint32_t seed = hash32(uint32_t(k) * 7919u + uint32_t(j) * 104729u + uint32_t(i) * 15485863u);
                    const double sx = rand01(hash32(seed + 1)), sy = rand01(hash32(seed + 2));
                    const size_t at = size_t(f.y + j) * size_t(width) + size_t(f.x + i);
                    // the sky: of the ways up that leave the face's front, how many get out (over
                    // at least half of them: a face turned down sees little of it however few)
                    int open = 0, valid = 0;
                    const V3 eye = p + f.n * 3.0;
                    for (int r = 0; r < kSkyRays; ++r) {
                        const V3 d = cosine_dir(V3{0, 1, 0}, r, kSkyRays, sx, sy);
                        if (dot(d, f.n) <= 0.0) continue;
                        ++valid;
                        if (!rays.blocked(eye, d, kSkyReach)) ++open;
                    }
                    sky[at] = float(double(open) / std::max(valid, kSkyRays / 2));
                    double rgb[3]{};
                    double lrgb[3]{};
                    for (size_t li_at = 0; li_at < f.lamps.size() + f.live.size(); ++li_at) {
                        const int li = li_at < f.lamps.size() ? f.lamps[li_at] : f.live[li_at - f.lamps.size()];
                        const BakeLamp& l = lamps[size_t(li)];
                        const double e = rect_light(pe, sn, l);
                        const double lum = e * (0.3 * l.rgb[0] + 0.59 * l.rgb[1] + 0.11 * l.rgb[2]);
                        if (lum < 0.0015) continue;
                        // (fewer shadow rays for those that give little here)
                        const int n = lum > 0.05 ? kLampRays : lum > 0.01 ? kLampRays / 2 : kLampRays / 4, nx = n >= 8 ? 4 : 2, ny = n / nx;
                        int seen = 0;
                        const V3 from = l.lift > 0 ? p + f.n * l.lift : p;
                        for (int r = 0; r < n; ++r) {
                            const double a = (r % nx + rand01(hash32(seed + 17u * uint32_t(r) + 3))) / nx * 2.0 - 1.0;
                            const double b = (r / nx + rand01(hash32(seed + 17u * uint32_t(r) + 4))) / ny * 2.0 - 1.0;
                            const V3 q = v3(l.c) + v3(l.a1) * a + v3(l.a2) * b;
                            const V3 d = q - from;
                            const double dl = len(d);
                            // (not the face itself, nor what is right by it: faces leant a little
                            // differently, the lamp at a low angle)
                            if (dl < 1.0 || !rays.blocked(from, d * (1.0 / dl), dl - 1.0, face_occ[k], 8.0)) ++seen;
                        }
                        const double s = e * seen / n;
                        if (l.anim >= 0) {
                            auto& list = raws[k];
                            auto it = std::find_if(list.begin(), list.end(), [&](const Raw& r) { return r.lamp == l.anim; });
                            if (it == list.end()) {
                                list.push_back({l.anim, std::vector<float>(size_t(f.w) * size_t(f.h), 0.0f)});
                                it = list.end() - 1;
                            }
                            it->s[size_t(j) * size_t(f.w) + size_t(i)] = float(s);
                            continue;
                        }
                        for (int c = 0; c < 3; ++c) (l.live ? lrgb : rgb)[c] += l.rgb[c] * s;
                    }
                    if (any_live)
                        for (int c = 0; c < 3; ++c) live[at * 3 + size_t(c)] = float(lrgb[c]);
                    for (int c = 0; c < 3; ++c) direct[at * 3 + size_t(c)] = float(rgb[c]);
                }
        }
    }));
    if (stopped || stop()) return false;
    lap(1);
    // what a face's direct light is at a point on it (its patch, bilinear)
    const auto direct_at = [&](const Patch& f, V3 p, double* rgb) {
        const double x = dot(p - f.o, f.u) / f.texel - 0.5, y = dot(p - f.o, f.v) / f.texel - 0.5;
        const double cx = std::clamp(x, 0.0, f.w - 1.0), cy = std::clamp(y, 0.0, f.h - 1.0);
        const int x0 = std::min(int(cx), f.w - 2 < 0 ? 0 : f.w - 2), y0 = std::min(int(cy), f.h - 2 < 0 ? 0 : f.h - 2);
        const int x1 = std::min(x0 + 1, f.w - 1), y1 = std::min(y0 + 1, f.h - 1);
        const double fx = cx - x0, fy = cy - y0;
        const auto at = [&](int i, int j) { return (size_t(f.y + j) * size_t(width) + size_t(f.x + i)) * 3; };
        for (int c = 0; c < 3; ++c)
            rgb[c] = (direct[at(x0, y0) + size_t(c)] * (1 - fx) + direct[at(x1, y0) + size_t(c)] * fx) * (1 - fy) +
                     (direct[at(x0, y1) + size_t(c)] * (1 - fx) + direct[at(x1, y1) + size_t(c)] * fx) * fy;
        if (any_live)
            for (int c = 0; c < 3; ++c)
                rgb[c] += (live[at(x0, y0) + size_t(c)] * (1 - fx) + live[at(x1, y0) + size_t(c)] * fx) * (1 - fy) +
                          (live[at(x0, y1) + size_t(c)] * (1 - fx) + live[at(x1, y1) + size_t(c)] * fx) * fy;
    };
    // one bounce: the lamps' light off what is round (as grey as kAlbedo)
    if (any_static)
        pool.run(jobs, paced([&](int job) {
            for (size_t k = size_t(job) * kChunk; k < std::min(faces.size(), size_t(job + 1) * kChunk); ++k) {
                if (stop()) {
                    stopped = true;
                    return;
                }
                const Patch& f = faces[k];
                if (!f.charted || !f.bounce) continue;
                for (int j = 0; j < f.h; ++j)
                    for (int i = 0; i < f.w; ++i) {
                        V3 p;
                        texel_at(f, i, j, p);
                        // (fading out by how far it is past the nearest lamp's reach: no step
                        // between the faces worked out and those not)
                        double past = 1e30;
                        for (const BakeLamp& l : lamps)
                            if (l.anim < 0) past = std::min(past, len(p - v3(l.c)) - l.reach);
                        const double fade = std::clamp((kBounceReach * 0.5 - past) / (kBounceReach * 0.25), 0.0, 1.0);
                        if (fade <= 0.0) continue;
                        const uint32_t seed = hash32(uint32_t(k) * 31337u + uint32_t(j) * 7907u + uint32_t(i) * 6151u + 99u);
                        const double sx = rand01(hash32(seed + 1)), sy = rand01(hash32(seed + 2));
                        double sum[3]{};
                        for (int r = 0; r < kBounceRays; ++r) {
                            const V3 d = cosine_dir(f.n, r, kBounceRays, sx, sy);
                            double t, u, v;
                            const int hit = rays.closest(p, d, kBounceReach, t, u, v);
                            if (hit < 0) continue;
                            const Patch& g = faces[size_t(occ_face[size_t(hit)])];
                            if (!g.charted || dot(g.n, d) >= 0.0) continue;  // (its back)
                            double rgb[3];
                            direct_at(g, p + d * t, rgb);
                            for (int c = 0; c < 3; ++c) sum[c] += rgb[c];
                        }
                        const size_t at = size_t(f.y + j) * size_t(width) + size_t(f.x + i);
                        for (int c = 0; c < 3; ++c) bounce[at * 3 + size_t(c)] = float(sum[c] * kAlbedo * fade / kBounceRays);
                    }
            }
        }));
    if (stopped || stop()) return false;
    lap(2);
    // smoothed within each patch (the rays' noise)
    out.width = width;
    out.height = height;
    out.texel = float(texel);
    out.texels.assign(texels * 4, 0);
    out.charts.assign(nt * LightBake::kChartFloats, 0.0f);
    pool.run(jobs, paced([&](int job) {
        for (size_t k = size_t(job) * kChunk; k < std::min(faces.size(), size_t(job + 1) * kChunk); ++k) {
            const Patch& f = faces[k];
            if (!f.charted) continue;
            float* ch = out.charts.data() + k * LightBake::kChartFloats;
            ch[0] = float(f.o.x), ch[1] = float(f.o.y), ch[2] = float(f.o.z), ch[3] = float(f.x);
            ch[4] = float(f.u.x / f.texel), ch[5] = float(f.u.y / f.texel), ch[6] = float(f.u.z / f.texel), ch[7] = float(f.y);
            ch[8] = float(f.v.x / f.texel), ch[9] = float(f.v.y / f.texel), ch[10] = float(f.v.z / f.texel), ch[11] = float(f.w + 4096 * f.h);
            for (int j = 0; j < f.h; ++j)
                for (int i = 0; i < f.w; ++i) {
                    // (3x3, the middle heaviest; the direct light less smoothed, to keep its shadows' edges)
                    double d[3]{}, bo[3]{}, sk = 0, wd = 0, wb = 0;
                    for (int dj = -1; dj <= 1; ++dj)
                        for (int di = -1; di <= 1; ++di) {
                            const int x = i + di, y = j + dj;
                            if (x < 0 || y < 0 || x >= f.w || y >= f.h) continue;
                            const double w = (di == 0 ? 2 : 1) * (dj == 0 ? 2 : 1), w2 = (di == 0 && dj == 0) ? w : w * 0.25;
                            const size_t at = size_t(f.y + y) * size_t(width) + size_t(f.x + x);
                            for (int c = 0; c < 3; ++c) {
                                d[c] += direct[at * 3 + size_t(c)] * w2;
                                bo[c] += bounce[at * 3 + size_t(c)] * w;
                            }
                            sk += sky[at] * w;
                            wd += w2;
                            wb += w;
                        }
                    const size_t at = size_t(f.y + j) * size_t(width) + size_t(f.x + i);
                    for (int c = 0; c < 3; ++c) out.texels[at * 4 + size_t(c)] = float_to_half(float(d[c] / wd + bo[c] / wb));
                    out.texels[at * 4 + 3] = float_to_half(float(sk / wb));
                }
            // the animated lamps' patches: smoothed as the direct light; not where it gives next to nothing
            if (!raws.empty())
                for (Raw& r : raws[k]) {
                    std::vector<float> sm(r.s.size());
                    float most = 0;
                    for (int j = 0; j < f.h; ++j)
                        for (int i = 0; i < f.w; ++i) {
                            double d = 0, wd = 0;
                            for (int dj = -1; dj <= 1; ++dj)
                                for (int di = -1; di <= 1; ++di) {
                                    const int x = i + di, y = j + dj;
                                    if (x < 0 || y < 0 || x >= f.w || y >= f.h) continue;
                                    const double w = (di == 0 ? 2 : 1) * (dj == 0 ? 2 : 1), w2 = (di == 0 && dj == 0) ? w : w * 0.25;
                                    d += r.s[size_t(y) * size_t(f.w) + size_t(x)] * w2;
                                    wd += w2;
                                }
                            sm[size_t(j) * size_t(f.w) + size_t(i)] = float(d / wd);
                            most = std::max(most, float(d / wd));
                        }
                    const BakeLamp* l = nullptr;
                    for (const BakeLamp& q : lamps)
                        if (q.anim == r.lamp) l = &q;
                    const double lum = l ? 0.3 * l->rgb[0] + 0.59 * l->rgb[1] + 0.11 * l->rgb[2] : 0.0;
                    if (most * lum < 0.0015) r.s.clear();
                    else r.s = std::move(sm);
                }
        }
    }));
    if (stop()) return false;
    // the patches into their atlas: rows of them, the tallest first
    if (!raws.empty()) {
        struct Place {
            int face, lamp, x, y;
            const std::vector<float>* s;
        };
        std::vector<Place> places;
        double area = 0;
        for (size_t k = 0; k < raws.size(); ++k)
            for (const Raw& r : raws[k])
                if (!r.s.empty()) {
                    places.push_back({int(k), r.lamp, 0, 0, &r.s});
                    area += double(faces[k].w) * faces[k].h;
                }
        if (!places.empty()) {
            std::sort(places.begin(), places.end(), [&](const Place& a, const Place& b) {
                const int ha = faces[size_t(a.face)].h, hb = faces[size_t(b.face)].h;
                return ha != hb ? ha > hb : a.face != b.face ? a.face < b.face : a.lamp < b.lamp;
            });
            int pw = 256;
            while (pw < 8192 && double(pw) * pw < area * 1.2) pw *= 2;
            int x = 0, y = 0, row = 0;
            for (Place& q : places) {
                const Patch& f = faces[size_t(q.face)];
                if (x + f.w > pw) x = 0, y += row, row = 0;
                q.x = x, q.y = y;
                x += f.w;
                row = std::max(row, f.h);
            }
            const int ph = (y + row + 3) & ~3;
            if (ph > 8192) return false;
            out.patch_width = pw;
            out.patch_height = ph;
            out.patch_texels.assign(size_t(pw) * size_t(ph), 0);
            std::stable_sort(places.begin(), places.end(), [](const Place& a, const Place& b) { return a.face < b.face; });
            out.patch_index.assign(nt * 2, 0);
            for (const Place& q : places) {
                const Patch& f = faces[size_t(q.face)];
                for (int j = 0; j < f.h; ++j)
                    for (int i = 0; i < f.w; ++i)
                        out.patch_texels[size_t(q.y + j) * size_t(pw) + size_t(q.x + i)] = float_to_half((*q.s)[size_t(j) * size_t(f.w) + size_t(i)]);
                int32_t* ix = out.patch_index.data() + size_t(q.face) * 2;
                if (ix[1] == 0) ix[0] = int32_t(out.patch_list.size() / 4);
                ++ix[1];
                out.patch_list.insert(out.patch_list.end(), {q.lamp, q.x, q.y, 0});
            }
        }
    }
    if (progress) progress->store(1000);
    return !stop();
}

bool save_light_bake(const LightBake& b, const std::string& path) {
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    const uint32_t head[6] = {0x424d4c53u /* SLMB */, uint32_t(LightBake::kVersion), uint32_t(b.width), uint32_t(b.height), uint32_t(b.charts.size()),
                              uint32_t(b.texels.size())};
    bool ok = std::fwrite(head, sizeof head, 1, f) == 1 && std::fwrite(&b.key, sizeof b.key, 1, f) == 1 && std::fwrite(&b.texel, sizeof b.texel, 1, f) == 1;
    ok = ok && (b.charts.empty() || std::fwrite(b.charts.data(), sizeof(float), b.charts.size(), f) == b.charts.size());
    ok = ok && (b.texels.empty() || std::fwrite(b.texels.data(), sizeof(uint16_t), b.texels.size(), f) == b.texels.size());
    const uint32_t patches[5] = {uint32_t(b.patch_width), uint32_t(b.patch_height), uint32_t(b.patch_texels.size()), uint32_t(b.patch_index.size()),
                                 uint32_t(b.patch_list.size())};
    ok = ok && std::fwrite(patches, sizeof patches, 1, f) == 1;
    ok = ok && (b.patch_texels.empty() || std::fwrite(b.patch_texels.data(), sizeof(uint16_t), b.patch_texels.size(), f) == b.patch_texels.size());
    ok = ok && (b.patch_index.empty() || std::fwrite(b.patch_index.data(), sizeof(int32_t), b.patch_index.size(), f) == b.patch_index.size());
    ok = ok && (b.patch_list.empty() || std::fwrite(b.patch_list.data(), sizeof(int32_t), b.patch_list.size(), f) == b.patch_list.size());
    ok = std::fclose(f) == 0 && ok;
    return ok;
}

bool load_light_bake(LightBake& b, const std::string& path, uint64_t key) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    uint32_t head[6]{};
    uint64_t k = 0;
    float texel = 0;
    bool ok = std::fread(head, sizeof head, 1, f) == 1 && std::fread(&k, sizeof k, 1, f) == 1 && std::fread(&texel, sizeof texel, 1, f) == 1;
    ok = ok && head[0] == 0x424d4c53u && head[1] == uint32_t(LightBake::kVersion) && k == key && head[5] == size_t(head[2]) * head[3] * 4 && head[2] <= 8192 &&
         head[3] <= 8192;
    if (ok) {
        b.width = int(head[2]);
        b.height = int(head[3]);
        b.key = k;
        b.texel = texel;
        b.charts.resize(head[4]);
        b.texels.resize(head[5]);
        ok = (b.charts.empty() || std::fread(b.charts.data(), sizeof(float), b.charts.size(), f) == b.charts.size()) &&
             (b.texels.empty() || std::fread(b.texels.data(), sizeof(uint16_t), b.texels.size(), f) == b.texels.size());
        uint32_t patches[5]{};
        ok = ok && std::fread(patches, sizeof patches, 1, f) == 1 && patches[0] <= 8192 && patches[1] <= 8192 && patches[2] == size_t(patches[0]) * patches[1] &&
             patches[4] % 4 == 0;
        if (ok) {
            b.patch_width = int(patches[0]);
            b.patch_height = int(patches[1]);
            b.patch_texels.resize(patches[2]);
            b.patch_index.resize(patches[3]);
            b.patch_list.resize(patches[4]);
            ok = (b.patch_texels.empty() || std::fread(b.patch_texels.data(), sizeof(uint16_t), b.patch_texels.size(), f) == b.patch_texels.size()) &&
                 (b.patch_index.empty() || std::fread(b.patch_index.data(), sizeof(int32_t), b.patch_index.size(), f) == b.patch_index.size()) &&
                 (b.patch_list.empty() || std::fread(b.patch_list.data(), sizeof(int32_t), b.patch_list.size(), f) == b.patch_list.size());
        }
    }
    std::fclose(f);
    return ok;
}

} // namespace scr
