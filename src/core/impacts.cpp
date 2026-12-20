#include "core/impacts.h"

#include "core/model3d.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string>

namespace scr::impacts {
namespace {

using Pt = std::array<double, 2>;

// The outline (or box) in the world.
std::vector<Pt> world_points(const Body& b) {
    const double c = std::cos(b.yaw), s = std::sin(b.yaw);
    auto place = [&](double lx, double lz) { return Pt{b.x + lx * c - lz * s, b.z + lx * s + lz * c}; };
    std::vector<Pt> out;
    if (b.outline && b.outline->size() >= 3) {
        for (const auto& p : *b.outline) out.push_back(place(p[0], p[1]));
    } else {
        out = {place(-b.half_w, b.front), place(b.half_w, b.front), place(b.half_w, b.rear), place(-b.half_w, b.rear)};
    }
    return out;
}

double cross2(const Pt& o, const Pt& a, const Pt& b) { return (a[0] - o[0]) * (b[1] - o[1]) - (a[1] - o[1]) * (b[0] - o[0]); }

bool inside(const std::vector<Pt>& poly, const Pt& p) {
    bool neg = false, pos = false;
    for (size_t i = 0; i < poly.size(); ++i) {
        const double c = cross2(poly[i], poly[(i + 1) % poly.size()], p);
        neg |= c < 0.0;
        pos |= c > 0.0;
        if (neg && pos) return false;
    }
    return true;
}

Pt centroid(const std::vector<Pt>& poly) {
    Pt c{0, 0};
    for (const Pt& p : poly) {
        c[0] += p[0];
        c[1] += p[1];
    }
    c[0] /= double(poly.size());
    c[1] /= double(poly.size());
    return c;
}

} // namespace

std::vector<std::array<int, 2>> body_outline(const Model& car, int wheel_y) {
    struct V { double x, y, z; };
    std::vector<V> vs;
    // (MAP4's cars carry their headlights' light on the road in fauto, 3300 units ahead of them:
    // only what is near the wheels is the body)
    double wx = 0, wf = 0, wr = 0;
    for (const Part& part : car.parts)
        if (part.wheel) {
            wx = std::max(wx, std::fabs(double(part.offset[0])));
            wf = std::min(wf, double(part.offset[2]));
            wr = std::max(wr, double(part.offset[2]));
        }
    for (const Part& part : car.parts) {
        const std::string& n = part.name;
        if (n != "fauto" && n != "rauto" && n != "MV_mauto" && n != "fai") continue;
        for (const Vec3i16& v : part.vertices) {
            const V q{double(v.x) + part.offset[0], double(v.y) + part.offset[1], double(v.z) + part.offset[2]};
            if (wx > 0 && (std::fabs(q.x) > wx + kOutlineSide || q.z < wf - kOutlineOverhang || q.z > wr + kOutlineOverhang)) continue;
            vs.push_back(q);
        }
    }
    if (vs.size() < 3) return {};
    double lo = vs[0].y, hi = vs[0].y;
    for (const V& v : vs) {
        lo = std::min(lo, v.y);
        hi = std::max(hi, v.y);
    }
    // the bottom is the end nearer the wheels
    const bool low_is_bottom = std::fabs(double(wheel_y) - lo) <= std::fabs(double(wheel_y) - hi);
    const double band = (hi - lo) * kOutlineBand;
    std::vector<Pt> pts;
    for (const V& v : vs)
        if (low_is_bottom ? v.y <= lo + band : v.y >= hi - band) pts.push_back({v.x, v.z});
    if (pts.size() < 3) return {};
    // convex hull (monotone chain), anticlockwise in (x, z)
    std::sort(pts.begin(), pts.end());
    pts.erase(std::unique(pts.begin(), pts.end()), pts.end());
    if (pts.size() < 3) return {};
    std::vector<Pt> h(pts.size() * 2);
    size_t k = 0;
    for (size_t i = 0; i < pts.size(); ++i) {
        while (k >= 2 && cross2(h[k - 2], h[k - 1], pts[i]) <= 0) --k;
        h[k++] = pts[i];
    }
    for (size_t i = pts.size() - 1, t = k + 1; i > 0; --i) {
        while (k >= t && cross2(h[k - 2], h[k - 1], pts[i - 1]) <= 0) --k;
        h[k++] = pts[i - 1];
    }
    h.resize(k - 1);
    // at most kOutlinePoints: drop the corner that cuts least off, one at a time
    while (h.size() > size_t(kOutlinePoints)) {
        size_t best = 0;
        double area = 1e300;
        for (size_t i = 0; i < h.size(); ++i) {
            const double a = std::fabs(cross2(h[(i + h.size() - 1) % h.size()], h[i], h[(i + 1) % h.size()]));
            if (a < area) {
                area = a;
                best = i;
            }
        }
        h.erase(h.begin() + std::ptrdiff_t(best));
    }
    std::vector<std::array<int, 2>> out;
    for (const Pt& p : h) out.push_back({int(std::lround(p[0])), int(std::lround(p[1]))});
    return out;
}

void outline_extents(const std::vector<std::array<int, 2>>& o, double& front, double& rear, double& half_w) {
    front = rear = half_w = 0;
    if (o.empty()) return;
    front = rear = o[0][1];
    for (const auto& p : o) {
        front = std::min(front, double(p[1]));
        rear = std::max(rear, double(p[1]));
        half_w = std::max(half_w, std::fabs(double(p[0])));
    }
}

double inverse_inertia(double front, double rear, double half_w) {
    const double len = std::fabs(rear - front), wid = half_w * 2.0;
    const double i = (len * len + wid * wid) / 12.0 * kInertiaScale;
    return i > 0.0 ? 1.0 / i : 0.0;
}

bool find_contact(const Body& a, const Body& b, Contact& c) {
    const std::vector<Pt> A = world_points(a), B = world_points(b);
    const Pt ca = centroid(A), cb = centroid(B);
    double best = 1e30, bx = 0, bz = 0;
    for (const std::vector<Pt>* poly : {&A, &B}) {
        const std::vector<Pt>& P = *poly;
        for (size_t i = 0; i < P.size(); ++i) {
            const Pt& p0 = P[i];
            const Pt& p1 = P[(i + 1) % P.size()];
            double ax = -(p1[1] - p0[1]), az = p1[0] - p0[0];
            const double l = std::sqrt(ax * ax + az * az);
            if (l <= 0.0) continue;
            ax /= l;
            az /= l;
            double amin = 1e300, amax = -1e300, bmin = 1e300, bmax = -1e300;
            for (const Pt& q : A) {
                const double d = q[0] * ax + q[1] * az;
                amin = std::min(amin, d);
                amax = std::max(amax, d);
            }
            for (const Pt& q : B) {
                const double d = q[0] * ax + q[1] * az;
                bmin = std::min(bmin, d);
                bmax = std::max(bmax, d);
            }
            const double overlap = std::min(amax, bmax) - std::max(amin, bmin);
            if (overlap <= 0.0) return false;
            if (overlap < best) {
                best = overlap;
                const double s = (cb[0] - ca[0]) * ax + (cb[1] - ca[1]) * az < 0.0 ? -1.0 : 1.0;
                bx = ax * s;
                bz = az * s;
            }
        }
    }
    c.nx = bx;
    c.nz = bz;
    c.depth = best;
    // The contact point: the corners of each outline inside the other, averaged; with none (the
    // edges cross), between the two outlines' deepest corners along the normal.
    double sx = 0, sz = 0;
    int n = 0;
    for (const Pt& p : A)
        if (inside(B, p)) { sx += p[0]; sz += p[1]; ++n; }
    for (const Pt& p : B)
        if (inside(A, p)) { sx += p[0]; sz += p[1]; ++n; }
    if (n > 0) {
        c.cx = sx / n;
        c.cz = sz / n;
    } else {
        size_t ia = 0, ib = 0;
        for (size_t i = 1; i < A.size(); ++i)
            if (A[i][0] * bx + A[i][1] * bz > A[ia][0] * bx + A[ia][1] * bz) ia = i;
        for (size_t i = 1; i < B.size(); ++i)
            if (B[i][0] * bx + B[i][1] * bz < B[ib][0] * bx + B[ib][1] * bz) ib = i;
        c.cx = (A[ia][0] + B[ib][0]) * 0.5;
        c.cz = (A[ia][1] + B[ib][1]) * 0.5;
    }
    return true;
}

double resolve(Body& a, Body& b, const Contact& c, double restitution, double friction) {
    const double rax = c.cx - a.x, raz = c.cz - a.z, rbx = c.cx - b.x, rbz = c.cz - b.z;
    // velocities of the contact point on each body, b relative to a
    const double vax = a.vx + a.w * -raz, vaz = a.vz + a.w * rax;
    const double vbx = b.vx + b.w * -rbz, vbz = b.vz + b.w * rbx;
    const double rvx = vbx - vax, rvz = vbz - vaz;
    const double vn = rvx * c.nx + rvz * c.nz;
    if (vn >= 0.0) return 0.0;  // parting already
    auto mass_along = [&](double ux, double uz) {
        const double ca = cross(rax, raz, ux, uz), cb = cross(rbx, rbz, ux, uz);
        return a.inv_m + b.inv_m + ca * ca * a.inv_i + cb * cb * b.inv_i;
    };
    const double kn = mass_along(c.nx, c.nz);
    if (kn <= 0.0) return 0.0;
    const double jn = -(1.0 + restitution) * vn / kn;
    double px = jn * c.nx, pz = jn * c.nz;
    // friction against the sliding along the contact, at most friction * jn
    double tx = rvx - vn * c.nx, tz = rvz - vn * c.nz;
    const double vt = std::sqrt(tx * tx + tz * tz);
    if (vt > 1e-6) {
        tx /= vt;
        tz /= vt;
        const double kt = mass_along(tx, tz);
        if (kt > 0.0) {
            const double jt = std::min(vt / kt, friction * jn);
            px -= jt * tx;
            pz -= jt * tz;
        }
    }
    // the impulse p acts on b, -p on a
    a.vx -= px * a.inv_m;
    a.vz -= pz * a.inv_m;
    a.w -= cross(rax, raz, px, pz) * a.inv_i;
    b.vx += px * b.inv_m;
    b.vz += pz * b.inv_m;
    b.w += cross(rbx, rbz, px, pz) * b.inv_i;
    return jn;
}

} // namespace scr::impacts
