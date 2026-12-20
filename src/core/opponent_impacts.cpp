// (ours) WEIGHTY collisions for the race: the player and the CPU cars as rigid bodies
// (core/impacts.h). Race::update runs these in place of car_collide_vs_cpu,
// opponent_find_cpu_contacts and opponent_avoid_player when Race::weighty is set.

#include "core/impacts.h"
#include "core/opponent.h"
#include "core/sim_clock.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace scr {
namespace {

int chop(double v) { return static_cast<int>(v); }

// The car model's outline where it has one (its extents then size the inertia).
void use_outline(impacts::Body& b, const std::vector<std::array<int, 2>>& outline) {
    if (outline.size() < 3) return;
    b.outline = &outline;
    impacts::outline_extents(outline, b.front, b.rear, b.half_w);
}

impacts::Body body_of(const Opponent& o) {
    impacts::Body b;
    b.x = o.pos_x;
    b.z = o.pos_z;
    b.yaw = o.yaw;
    b.front = o.box_front;
    b.rear = o.box_rear;
    b.half_w = o.box_half_w;
    b.vx = double(o.speed) * o.dir_x + o.shove_x;
    b.vz = double(o.speed) * o.dir_z + o.shove_z;
    b.w = o.hit_yaw_rate;
    use_outline(b, o.setup.outline);
    b.inv_i = impacts::inverse_inertia(b.front, b.rear, b.half_w) * impacts::kCarYawCpu;
    return b;
}

impacts::Body body_of(const Car& p) {
    impacts::Body b;
    b.x = p.pos_x;
    b.z = p.pos_z;
    b.yaw = p.yaw;
    b.front = p.probe[0].local_z;
    b.rear = p.probe[1].local_z;
    b.half_w = std::abs(p.track_width) * 0.5 + impacts::kBodyMargin;  // (track_width is negative: right minus left)
    b.vx = double(p.speed) * std::sin(double(p.yaw)) + p.shove_x;
    b.vz = -double(p.speed) * std::cos(double(p.yaw)) + p.shove_z;
    b.w = double(p.yaw_rate) + p.knock_rate;
    use_outline(b, p.setup.outline);
    b.inv_i = impacts::inverse_inertia(b.front, b.rear, b.half_w) * impacts::kCarYawPlayer;
    return b;
}

// A CPU car's new velocity: along its line to the speed (never below 0), the rest to the shove.
void take_velocity(Opponent& o, const impacts::Body& b) {
    const double dvx = b.vx - (double(o.speed) * o.dir_x + o.shove_x);
    const double dvz = b.vz - (double(o.speed) * o.dir_z + o.shove_z);
    const double along = dvx * o.dir_x + dvz * o.dir_z;
    double sx = dvx - along * o.dir_x, sz = dvz - along * o.dir_z;
    double s = double(o.speed) + along;
    if (s < 0.0) {
        sx += s * o.dir_x;
        sz += s * o.dir_z;
        s = 0.0;
    }
    o.speed = float(s);
    o.shove_x = float(double(o.shove_x) + sx);
    o.shove_z = float(double(o.shove_z) + sz);
    o.hit_yaw_rate = float(b.w);
    o.since_contact = 0.0f;
}

void take_velocity(Car& p, const impacts::Body& b) {
    const double vx0 = double(p.speed) * std::sin(double(p.yaw)) + p.shove_x;
    const double vz0 = -double(p.speed) * std::cos(double(p.yaw)) + p.shove_z;
    p.add_impulse(float(b.vx - vx0), float(b.vz - vz0));
    // the turn a contact gives, limited (a frame, and in all)
    double dw = std::clamp(b.w - double(p.yaw_rate) - p.knock_rate, -impacts::kMaxYawKick, impacts::kMaxYawKick);
    if (dw * p.knock_yaw > 0.0) dw *= std::max(0.0, 1.0 - std::fabs(double(p.knock_yaw)) / impacts::kKnockMax);
    const double cap = std::max(std::fabs(double(p.knock_rate)), impacts::kMaxContactYaw);
    p.knock_rate = float(std::clamp(double(p.knock_rate) + dw, -cap, cap));
}

void move(Opponent& o, double dx, double dz) {
    const int ix = chop(dx), iz = chop(dz);
    o.lateral_x += ix;
    o.lateral_z += iz;
    o.pos_x += ix;
    o.pos_z += iz;
}

} // namespace

bool Race::weighty_room(int x, int z) const {
    return track_ && ground_query(*track_, x, z, true).has_value();
}

void Race::weighty_position(Opponent& o) {
    const double dt = dt_;
    // The knock's yaw: damped like the player's (car_integrate_motion's 0x140) and caught by the
    // driver; too far round and the car spins out (the original's crash state 3).
    o.hit_yaw_rate = float(double(pow_table(pow_row_, 0x140 / 4)) * o.hit_yaw_rate - double(o.hit_yaw) * impacts::kCpuYawSpring * dt);
    o.hit_yaw = float(double(o.hit_yaw_rate) * dt + o.hit_yaw);
    if (std::fabs(o.hit_yaw) > impacts::kCpuSpinOut) {
        if (o.crash_state == 0) {
            o.crash_state = 3;
            o.speed = o.speed * 0.5f;
            o.crash_yaw = o.hit_yaw;  // the spin (crash state 3) goes on from where the knock turned it
        }
        o.hit_yaw = o.hit_yaw_rate = 0.0f;
    }
    // The shove moves the car off its line until something is in the way.
    int moved_x = 0, moved_z = 0;
    const double len = std::sqrt(double(o.shove_x) * o.shove_x + double(o.shove_z) * o.shove_z);
    if (len > 0.0) {
        const double dx = double(o.shove_x) * dt + o.shove_rem_x, dz = double(o.shove_z) * dt + o.shove_rem_z;
        const int ix = chop(dx), iz = chop(dz);
        const int nx = o.line_x + o.lateral_x + ix, nz = o.line_z + o.lateral_z + iz;
        const double side = double(o.box_half_w) / len;
        if (weighty_room(chop(nx + o.shove_x * side), chop(nz + o.shove_z * side))) {
            o.lateral_x += ix;
            o.lateral_z += iz;
            moved_x += ix;
            moved_z += iz;
            o.shove_rem_x = float(dx - ix);
            o.shove_rem_z = float(dz - iz);
            const double decel = double(impacts::kCpuShoveDecel) * dt;
            const double k = len <= decel ? 0.0 : (len - decel) / len;
            o.shove_x = float(o.shove_x * k);
            o.shove_z = float(o.shove_z * k);
        } else {
            o.shove_x = o.shove_z = 0.0f;  // against the wall
        }
        if (o.shove_x == 0.0f && o.shove_z == 0.0f) o.shove_rem_x = o.shove_rem_z = 0.0f;
    }
    // Back to the racing line a while after the last knock, gently; at once where the road bends
    // away under the car (its side towards the offset off the road).
    o.since_contact = float(double(o.since_contact) + dt);
    o.squeezed = std::max(0.0f, float(double(o.squeezed) - dt));
    if (o.lateral_x != 0 || o.lateral_z != 0) {
        const double ox = o.lateral_x, oz = o.lateral_z, off = std::sqrt(ox * ox + oz * oz);
        if (!weighty_room(chop(o.line_x + ox + ox / off * o.box_half_w), chop(o.line_z + oz + oz / off * o.box_half_w)))
            o.squeezed = impacts::kCpuOffRoadHold;
    }
    const bool squeezed = o.squeezed > 0.0f;
    if ((squeezed || (o.since_contact > impacts::kCpuRecoverDelay && len == 0.0)) && (o.lateral_x != 0 || o.lateral_z != 0)) {
        const double ox = o.lateral_x, oz = o.lateral_z, off = std::sqrt(ox * ox + oz * oz);
        const double step = (squeezed ? double(impacts::kCpuOffRoadRecover)
                                      : std::min(off * impacts::kCpuRecoverRate, double(impacts::kCpuRecoverSpeed))) * dt;
        int ix, iz;
        if (off <= 2.0 || step >= off) {
            ix = -o.lateral_x;
            iz = -o.lateral_z;
        } else {
            ix = chop(-ox / off * step);
            iz = chop(-oz / off * step);
            if (ix == 0 && iz == 0) {  // less than a unit a frame: a unit on the longer side
                if (std::abs(o.lateral_x) >= std::abs(o.lateral_z)) ix = o.lateral_x > 0 ? -1 : 1;
                else iz = o.lateral_z > 0 ? -1 : 1;
            }
        }
        o.lateral_x += ix;
        o.lateral_z += iz;
        moved_x += ix;
        moved_z += iz;
    }
    // The car points where it is going: its sideways movement against its speed.
    const double rx = std::cos(double(o.line_yaw)), rz = std::sin(double(o.line_yaw));
    const double side_v = (double(moved_x) * rx + double(moved_z) * rz) / std::max(dt, 1e-4);
    const float target = float(std::clamp(std::atan2(side_v, std::max(double(o.speed), 2000.0)), -0.35, 0.35));
    o.recover_yaw = lerp(o.recover_yaw, target, 0x4c);
}

void Race::weighty_avoid(Opponent& o) {
    // opponent_avoid_player's swerve round the slower player, at a steering pace instead of a jump.
    const Car& p = player;
    const float r = float(o.collision_radius * 3);
    const int fx = chop(std::sin(double(o.yaw)) * double(r) + double(o.pos_x));
    const int fz = chop(double(o.pos_z) - std::cos(double(o.yaw)) * double(r));
    if (std::abs(fx - p.pos_x) >= 5000 || std::abs(fz - p.pos_z) >= 5000 || !(p.speed < o.speed)) return;
    const int limit = o.collision_radius * 2 + p.collision_radius;
    const int pb[2][2] = {{p.front_x, p.front_z}, {p.rear_x, p.rear_z}};
    double wx = 0, wz = 0;
    for (const auto& b : pb) {
        const int dx = fx - b[0], dz = fz - b[1];
        const double dist = std::sqrt(double(dx) * dx + double(dz) * dz);
        if (dist >= limit) continue;
        const double nx = dx / (dist + 1.0), nz = dz / (dist + 1.0);
        wx += limit * nx - dx;
        wz += limit * nz - dz;
    }
    const double want = std::sqrt(wx * wx + wz * wz);
    if (want <= 0.0) return;
    const double step = std::min(want, double(impacts::kCpuAvoidSpeed) * dt_);
    const double mx = wx / want * step, mz = wz / want * step;
    if (!weighty_room(chop(o.pos_x + mx + wx / want * o.box_half_w), chop(o.pos_z + mz + wz / want * o.box_half_w))) return;
    move(o, mx, mz);
    o.since_contact = 0.0f;
}

void Race::weighty_contacts() {
    Car& p = player;
    p.update_bumpers();
    auto close_to = [](int ax, int az, int bx, int bz) { return std::abs(ax - bx) < 3000 && std::abs(az - bz) < 3000; };
    // the overlap shared out (equal masses), all of it to one car if the other has no room
    auto separate = [&](const impacts::Contact& c, auto&& room_a, auto&& move_a, auto&& room_b, auto&& move_b) {
        const double d = std::min(c.depth - impacts::kSlop, impacts::kMaxSeparation);
        if (d <= 0.0) return;
        const bool ra = room_a(-c.nx * d * 0.5, -c.nz * d * 0.5), rb = room_b(c.nx * d * 0.5, c.nz * d * 0.5);
        if (ra && rb) {
            move_a(-c.nx * d * 0.5, -c.nz * d * 0.5);
            move_b(c.nx * d * 0.5, c.nz * d * 0.5);
        } else if (ra) {
            move_a(-c.nx * d, -c.nz * d);
        } else if (rb) {
            move_b(c.nx * d, c.nz * d);
        }
    };
    auto cpu_room = [this](Opponent& o) {
        return [this, &o](double dx, double dz) {
            const double l = std::sqrt(dx * dx + dz * dz);
            if (l <= 0.0) return true;
            return weighty_room(chop(o.pos_x + dx + dx / l * o.box_half_w), chop(o.pos_z + dz + dz / l * o.box_half_w));
        };
    };
    auto cpu_move = [](Opponent& o) { return [&o](double dx, double dz) { move(o, dx, dz); }; };
    auto player_room = [](double, double) { return true; };  // (the walls push the player back)
    auto player_move = [&p](double dx, double dz) {
        p.pos_x += chop(dx);
        p.pos_z += chop(dz);
    };
    // the player against the CPU cars
    if (p.crash_state == 0) {
        for (Opponent& o : opponents) {
            if (!o.active || o.crash_state != 0 || !close_to(p.pos_x, p.pos_z, o.pos_x, o.pos_z)) continue;
            impacts::Body a = body_of(p), b = body_of(o);
            impacts::Contact c;
            if (!impacts::find_contact(a, b, c)) continue;
            const double jn = impacts::resolve(a, b, c, impacts::kCarRestitution, impacts::kCarFriction);
            if (jn > 0.0) {
                take_velocity(p, a);
                take_velocity(o, b);
            }
            o.since_contact = 0.0f;
            if (jn > impacts::kSoundImpulse) cpu_hit_sound = true;
            separate(c, player_room, player_move, cpu_room(o), cpu_move(o));
        }
    }
    // the CPU cars against each other
    for (size_t i = 0; i < opponents.size(); ++i) {
        Opponent& o = opponents[i];
        if (!o.active || o.crash_state != 0) continue;
        for (size_t j = i + 1; j < opponents.size(); ++j) {
            Opponent& q = opponents[j];
            if (!q.active || q.crash_state != 0 || !close_to(o.pos_x, o.pos_z, q.pos_x, q.pos_z)) continue;
            impacts::Body a = body_of(o), b = body_of(q);
            impacts::Contact c;
            if (!impacts::find_contact(a, b, c)) continue;
            if (impacts::resolve(a, b, c, impacts::kCarRestitution, impacts::kCarFriction) > 0.0) {
                take_velocity(o, a);
                take_velocity(q, b);
            }
            o.since_contact = q.since_contact = 0.0f;
            separate(c, cpu_room(o), cpu_move(o), cpu_room(q), cpu_move(q));
        }
    }
    for (Opponent& o : opponents) {
        if (o.crash_state != 0 || !o.active) continue;
        // opponent_find_cpu_contacts' end: a sudden loss of speed tumbles or spins the car
        if (5000.0f < o.prev_speed - o.speed) o.crash_state = ((o.pos_x + o.pos_z) >> 2 & 1) + 2;
        else weighty_avoid(o);
    }
}

} // namespace scr
