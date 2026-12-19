#include "core/impacts.h"

#include <algorithm>
#include <cmath>

namespace scr::impacts {
namespace {

struct Box {
    double cx, cz;    // centre
    double fx, fz;    // forward
    double rx, rz;    // right
    double hl, hw;    // half length, half width
};

Box box_of(const Body& b) {
    Box o;
    o.fx = std::sin(b.yaw);
    o.fz = -std::cos(b.yaw);
    o.rx = std::cos(b.yaw);
    o.rz = std::sin(b.yaw);
    // local z is -forward: the box's middle is (front + rear) / 2 along it
    const double mid = (b.front + b.rear) * 0.5;
    o.cx = b.x - o.fx * mid;
    o.cz = b.z - o.fz * mid;
    o.hl = std::fabs(b.rear - b.front) * 0.5;
    o.hw = b.half_w;
    return o;
}

double radius_on(const Box& b, double ux, double uz) {
    return b.hl * std::fabs(b.fx * ux + b.fz * uz) + b.hw * std::fabs(b.rx * ux + b.rz * uz);
}

bool inside(const Box& b, double px, double pz) {
    const double dx = px - b.cx, dz = pz - b.cz;
    return std::fabs(dx * b.fx + dz * b.fz) <= b.hl && std::fabs(dx * b.rx + dz * b.rz) <= b.hw;
}

void corners(const Box& b, double out[4][2]) {
    const double s[4][2] = {{1, 1}, {1, -1}, {-1, 1}, {-1, -1}};
    for (int i = 0; i < 4; ++i) {
        out[i][0] = b.cx + b.fx * b.hl * s[i][0] + b.rx * b.hw * s[i][1];
        out[i][1] = b.cz + b.fz * b.hl * s[i][0] + b.rz * b.hw * s[i][1];
    }
}

} // namespace

double inverse_inertia(double front, double rear, double half_w) {
    const double len = std::fabs(rear - front), wid = half_w * 2.0;
    const double i = (len * len + wid * wid) / 12.0 * kInertiaScale;
    return i > 0.0 ? 1.0 / i : 0.0;
}

bool find_contact(const Body& a, const Body& b, Contact& c) {
    const Box A = box_of(a), B = box_of(b);
    const double dx = B.cx - A.cx, dz = B.cz - A.cz;
    const double axes[4][2] = {{A.fx, A.fz}, {A.rx, A.rz}, {B.fx, B.fz}, {B.rx, B.rz}};
    double best = 1e30, bx = 0, bz = 0;
    for (const auto& ax : axes) {
        const double d = dx * ax[0] + dz * ax[1];
        const double overlap = radius_on(A, ax[0], ax[1]) + radius_on(B, ax[0], ax[1]) - std::fabs(d);
        if (overlap <= 0.0) return false;
        if (overlap < best) {
            best = overlap;
            const double s = d < 0.0 ? -1.0 : 1.0;
            bx = ax[0] * s;
            bz = ax[1] * s;
        }
    }
    c.nx = bx;
    c.nz = bz;
    c.depth = best;
    // The contact point: the corners of each box inside the other, averaged; with none (the
    // edges cross), between the two boxes' deepest corners along the normal.
    double ca[4][2], cb[4][2];
    corners(A, ca);
    corners(B, cb);
    double sx = 0, sz = 0;
    int n = 0;
    for (int i = 0; i < 4; ++i) {
        if (inside(B, ca[i][0], ca[i][1])) { sx += ca[i][0]; sz += ca[i][1]; ++n; }
        if (inside(A, cb[i][0], cb[i][1])) { sx += cb[i][0]; sz += cb[i][1]; ++n; }
    }
    if (n > 0) {
        c.cx = sx / n;
        c.cz = sz / n;
    } else {
        int ia = 0, ib = 0;
        for (int i = 1; i < 4; ++i) {
            if (ca[i][0] * bx + ca[i][1] * bz > ca[ia][0] * bx + ca[ia][1] * bz) ia = i;
            if (cb[i][0] * bx + cb[i][1] * bz < cb[ib][0] * bx + cb[ib][1] * bz) ib = i;
        }
        c.cx = (ca[ia][0] + cb[ib][0]) * 0.5;
        c.cz = (ca[ia][1] + cb[ib][1]) * 0.5;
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
