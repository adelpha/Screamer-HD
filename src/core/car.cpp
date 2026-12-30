#include "core/car.h"

#include "core/impacts.h"
#include "core/sim_clock.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace scr {
namespace {

constexpr float kPi = 3.1415927410125732f;   // the game's float pi
constexpr float kTwoPi = 6.2831854820251465f;
constexpr float kHalfPi = 1.5707963705062866f;

float rd_f32(const uint8_t* p, size_t o) {
    float v;
    std::memcpy(&v, p + o, 4);
    return v;
}
int32_t rd_i32(const uint8_t* p, size_t o) {
    int32_t v;
    std::memcpy(&v, p + o, 4);
    return v;
}

int chop(double v) { return static_cast<int>(v); }  // __CHP: truncate toward zero
double safe_sqrt(double v) { return v >= 0.0 ? std::sqrt(v) : 0.0; }


// Gear factors for the engine's pull (0x101d84, indexed by gear; gear 0 is unused).
constexpr float kGearPull[7] = {0.0f, 5.0f, 3.5f, 2.0f, 0.95f, 0.78f, 0.72f};

} // namespace

CarSetup car_setup(const uint8_t* d, const Model& model) {
    CarSetup s;
    s.animation = rd_i32(d, 0x0c);
    s.maxspd = rd_f32(d, 0x10);
    s.maxrpm = rd_f32(d, 0x14);
    s.grip = rd_f32(d, 0x18);
    s.accel = rd_f32(d, 0x1c);
    s.shiftmode = rd_i32(d, 0x20);
    s.n_shifts = std::clamp(rd_i32(d, 0x24), 1, 6);
    for (size_t i = 0; i < 6; ++i) s.sh_rap[i] = rd_f32(d, 0x28 + 4 * i);
    // Wheel order of PlayerCar.wheel: flx/fli, blx/rli, frx/fri, brx/rri (0x101d58); the
    // wheel position is the placement of the inner part.
    const char* inner[4] = {"fli", "rli", "fri", "rri"};
    for (size_t w = 0; w < 4; ++w)
        for (const Part& p : model.parts)
            if (p.name == inner[w]) {
                s.wheel_pos[w] = {p.offset[0], p.offset[2]};
                s.wheel_y = p.offset[1];
            }
    s.outline = impacts::body_outline(model, s.wheel_y);
    return s;
}

void Car::reset(const CarSetup& su, const Track& track, int x, int z) {
    *this = Car{};
    setup = su;
    for (size_t i = 0; i < 4; ++i) {
        wheel[i].local_x = su.wheel_pos[i][0];
        wheel[i].local_z = su.wheel_pos[i][1];
        probe[i].local_x = wheel[i].local_x;
        probe[i].local_z = wheel[i].local_z + ((i & 1) == 0 ? -250 : 150);
    }
    front_local_z = probe[2].local_z + (probe[3].local_z - probe[2].local_z) / 4;
    rear_local_z = probe[3].local_z + (probe[2].local_z - probe[3].local_z) / 4;
    collision_radius = std::abs((front_local_z - rear_local_z) / 2);
    track_width = -(wheel[0].local_x - wheel[2].local_x);
    wheelbase = -(wheel[0].local_z - wheel[1].local_z);
    rpm_per_speed = float(double(su.maxrpm / su.maxspd) * 0.02223);
    engine_drag = float(double(su.maxspd) * 0.03);
    brake_decel = float(double(su.maxspd) * 0.3);
    slide_threshold = float(double(su.maxspd) * 0.3);
    grip_limit = su.grip * 16000.0f;
    skid_brake_limit = su.grip * 26000.0f;
    max_accel = su.grip * 16000.0f;
    brake_skid_limit = su.grip * 11500.0f;

    pos_x = x;
    pos_z = z;
    if (const TrackPoint* p = nearest_track_point(track, x, z)) {
        float h = p->heading;
        if (kPi * 2 <= h) h += -kTwoPi;  // track_find_nearest_point keeps it in 0..2pi
        yaw = h;
    }
    prev_speed = speed;
    // car_update_track_contact, as player_car_load ends with it.
    corner_probes(track);
    resolve_corner_probes(track);
    wheel_ground(track);
    body_from_wheels();
}

float Car::lerp(float value, float target, int k) const {
    // lerp_toward: target + (value - target) * pow(0.5 + 0.005 k, 50 / (fps + 1))
    return float((double(value) - double(target)) * double(pow_table(pow_row_, k)) + double(target));
}

uint32_t Car::render_animation() const {
    // car_integrate_motion: CarData.animation | 0x4000 when not braking | 0x2000 when slow.
    return uint32_t(setup.animation) | (brake == 0.0f ? 0x4000u : 0u) | (speed <= 4000.0f ? 0x2000u : 0u);
}

void Car::update(const Track& track, const CarInput& in_raw, float frame_time, int pow_row) {
    CarInput in = in_raw;  // (the gearbox may set the brake input, as the original's global)
    dt_ = frame_time;
    pow_row_ = pow_row;
    crash_sound = wall_sound = false;
    // race_frame order for the player: integrate, driving, dynamics, track contact.
    integrate_motion();
    engine_gearbox(in);
    update_throttle(in);
    update_brake(in);
    update_steering(in);
    wheel_loads();
    update_skid(in);
    if (smoke_cue_) smoke_spawn();  // car_update_skid
    crash_update(track);
    update_spin();
    smoke_update();
    ++frame_counter;
    // car_update_track_contact (progress and checkpoints are not ported)
    corner_probes(track);
    resolve_corner_probes(track);
    apply_wall_push(track);
    wheel_ground(track);
    const float speed_in = speed;
    update_track_heading(track);
    if (weighty) weighty_unstick(track, speed_in);
    body_from_wheels();
}

void Car::camera_update() {
    // camera_update (after the collisions): camera_mode_car, the views of camera mode 1, 6
    // and 9 (F3, F4), keeps the yaw in 0..2pi; the bumper and cockpit views
    // (camera_mode_chase), the replays' trackside camera and the TV camera leave it alone.
    if (!camera_car_mode) return;
    if (kTwoPi < yaw) yaw += -kTwoPi;
    else if (yaw < 0.0f) yaw += kTwoPi;
}

void Car::integrate_motion() {
    if (pitch < 0.0f) pitch += kTwoPi;
    if (yaw < 0.0f) yaw += kTwoPi;
    if (roll < 0.0f) roll += kTwoPi;
    if (kTwoPi < yaw) yaw += -kTwoPi;
    prev_speed = speed;
    const double speed_factor = 1.0;  // 0x300, network catch-up (and +0x10 / +0x18, network pushes: 0)
    const double dt = dt_;
    if (crash_state != 0) {
        const double v = speed;
        pos_x = chop(std::sin(double(yaw)) * v * dt + double(pos_x));
        pos_z = chop(0.0 - std::cos(double(yaw)) * v * dt + double(pos_z));
    } else if (steer == 0.0f) {
        const double cp = std::cos(double(pitch)), ncp = -std::cos(double(pitch));  // (doubles on the stack)
        const float fx = float(std::sin(double(yaw)) * cp);
        const float fz = float(std::cos(double(yaw)) * ncp);
        pos_x = chop(double(fx) * double(speed) * dt * speed_factor + 0.0 + double(pos_x));
        pos_z = chop(double(fz) * double(speed) * dt * speed_factor + 0.0 + double(pos_z));
    } else {
        // Along the turning circle computed by car_update_steering last frame.
        const float ax = float(arc_dx), az = float(arc_dz);
        pos_x = chop(std::fabs(std::cos(double(roll))) * double(ax) * speed_factor + 0.0 + double(pos_x));
        pos_z = chop(std::fabs(std::cos(double(roll))) * double(az) * speed_factor + 0.0 + double(pos_z));
    }
    pos_x = chop(double(impact_vel_x) * double(impact_timer) * dt + double(pos_x));
    pos_z = chop(double(impact_vel_z) * double(impact_timer) * dt + double(pos_z));
    yaw_rate = pow_table(pow_row_, 0x140 / 4) * yaw_rate;
    yaw = float(double(yaw_rate) * dt + double(yaw));
    impact_timer = pow_table(pow_row_, 0x16c / 4) * impact_timer;
    if (std::fabs(double(impact_timer)) < 250.0) impact_timer = 0.0f;
    if (weighty) weighty_shove();
    // Sideways slide while skidding.
    const double slide = safe_sqrt(std::fabs(std::cos(double(roll))) * 2.0);
    pos_x = chop(slide * dt_ * double(skid_level * slip_a) + double(pos_x));
    pos_z = chop(slide * dt_ * double(skid_level * slip_b) + double(pos_z));
}

void Car::engine_gearbox(CarInput& in) {
    // car_update_engine_gearbox. Every expression is evaluated at FPU precision (double, as
    // DOSBox runs the x87) and rounded to float only where the original stores a float.
    const double maxrpm = setup.maxrpm;
    const double dt = dt_;
    if (in.coasting) in.brake = ControlSetup::sign(in.setup.b[kActBrake].dir) << 9;  // (DAT_00119804's sign << 9)
    if (in.coasting || !in.race_started) {
        engine_rpm = lerp(engine_rpm, float(double(throttle) * maxrpm), in.coasting ? 0x3d : 0x4b);
        if (double(speed) < dt * 500.0) gear = 0;
        return;
    }
    if (setup.shiftmode == 0) {
        // a gear input counts with its binding's direction (0x119858, 0x119874); held, it
        // changes one gear (the latch opens when neither is pressed)
        if (ControlSetup::sign(in.gear_up) == in.setup.b[kActGearUp].dir && in.gear_up != 0) {
            if (gear < setup.n_shifts && !gear_latch) { ++gear; gear_latch = true; }
        } else if (ControlSetup::sign(in.gear_down) == in.setup.b[kActGearDown].dir && in.gear_down != 0) {
            if (gear > 0 && !gear_latch) { --gear; gear_latch = true; }
        } else {
            gear_latch = false;
        }
    } else {
        if (float(gear + 8500) < engine_rpm) {
            if (gear < setup.n_shifts) ++gear;
        } else if (engine_rpm < float(4000 - gear) && gear > 1) {
            --gear;
        }
        if (crash_state == 5) gear = 1;
    }
    if (gear != 0) {
        const double ratio = setup.sh_rap[size_t(gear - 1)];
        speed_limit = float(double(setup.maxspd) - (1.0 + std::sin(double(pitch)) * 4.0) * 1000.0);
        if (double(setup.grip) * 6000.0 < double(engine_rpm) && speed < 2000.0f &&
            ControlSetup::sign(in.accel) == in.setup.b[kActAccel].dir && std::abs(in.accel) >= 0xc9) {
            // Wheelspin at the start: the revs drop instead of following speed.
            set_state(5);
            engine_rpm = float(double(engine_rpm) - dt * 500.0);
        } else {
            engine_rpm = float(double(speed) * double(rpm_per_speed) * ratio);
            if (crash_state == 5) crash_state = 6;
        }
        const float top = float(maxrpm / (double(rpm_per_speed) * ratio));  // top speed in this gear
        float pull, gain;
        if (setup.n_shifts == 1) {
            gain = setup.accel;
            pull = float(safe_sqrt((double(top) - double(speed)) / double(top)));
        } else {
            float t = float(2.0 - (double(top) - double(speed)) / (double(top) * 0.5) + -1.0);
            if (gear == 1 && t < 0.0f) t = 0.2f;
            pull = float((std::sin(double(t) * double(kHalfPi)) + 1.0) * 0.5);
            gain = float(double(setup.accel) * double(kGearPull[std::min(gear, 6)]));
        }
        if (double(engine_rpm) < double(throttle) * maxrpm) {
            const double push = double(throttle) * double(gain) * double(pull);
            engine_rpm = float((push - std::sin(double(pitch)) * 100.0) * dt + double(engine_rpm));
        }
        const double rpm = engine_rpm;
        if (maxrpm < rpm) {
            const double over = (rpm - maxrpm) * 2.0;
            engine_rpm = float(double(engine_rpm) - (std::sin(double(pitch)) * 100.0 + 4000.0 + over) * dt);
            if (double(engine_rpm) < maxrpm * double(throttle)) engine_rpm = float(maxrpm * double(throttle));
        } else if (double(throttle) * maxrpm < rpm) {
            engine_rpm = float(double(engine_rpm) - safe_sqrt(rpm / maxrpm) * double(engine_drag) * dt);
            if (double(engine_rpm) < maxrpm * double(throttle)) engine_rpm = float(maxrpm * double(throttle));
        }
        const float old = speed;
        speed = crash_state == 5 ? float(dt * 1000.0 + double(speed))
                                 : float(double(engine_rpm) / (double(rpm_per_speed) * ratio));
        if (speed_limit < speed) speed = speed_limit;
        if (double(max_accel) * dt < double(old) - double(speed)) braking = 1.0f;
    } else {
        speed = float(double(speed) - dt * 500.0);
        if (speed < 0.0f) speed = 0.0f;
        engine_rpm = lerp(engine_rpm, float(double(throttle) * maxrpm), 0x4b);
    }
    if (double(speed) < dt * 500.0) gear = 0;
}

void Car::update_throttle(const CarInput& in) {
    if (0.0f <= throttle && skid == 0.0f && crash_state == 0 && braking == 0.0f && spin_state == 0 && !in.coasting &&
        ControlSetup::sign(in.accel) == in.setup.b[kActAccel].dir) {
        throttle = float(std::abs(in.accel)) / 1023.0f;
    } else {
        throttle = 0.0f;
    }
}

void Car::update_brake(const CarInput& in) {
    if (ControlSetup::sign(in.brake) == in.setup.b[kActBrake].dir && in.brake != 0) {
        // A pedal (a joystick axis) sets the brake directly; anything else ramps it up to 1.
        brake = in.setup.brake_pedal() ? float(std::abs(in.brake)) / 1023.0f : lerp(brake, 1.0f, 0x52);
    } else {
        brake = 0.0f;
    }
    if (double(drift_angle) < 0.1) {
        const float decel = float(double(brake_decel) * double(dt_) * double(brake));
        speed = speed - decel;
        if (speed < 0.0f) speed = 0.0f;
        if (double(brake_skid_limit) < double(brake) * double(speed) && spin_state == 0) {
            // too hard on the brakes: a skid, or with a front wheel on a bumpy surface
            // (brake_mode) the car spins round
            if (!bumpy_front) braking = brake;
            else spin_state = 1;
        }
    }
}

void Car::update_steering(const CarInput& in) {
    const int k = crash_state == 5 ? 0x58 : (braking == 0.0f && skid == 0.0f && spin_state == 0) ? 0x50 : 0x55;
    steer_max = float((1.0 - safe_sqrt(double(speed) / double(setup.maxspd))) * 0.2967059910297394 + 0.01745329238474369);
    const float mirror = in.mirror ? -1.0f : 1.0f;  // g_race_options & 0x10 (MIRRO cheat)
    float target = -(float(in.steer) * 0.0009765625f * steer_max) * mirror;
    const int mode = in.setup.steer_mode();  // 0x119814 (compared unsigned)
    if (mode == 0) {
        // a joystick: the axis is the angle (snapped while the tyres grip)
        steer = (k == 0x50) ? target : lerp(steer, target, k);
    } else if (mode == 1) {
        // two keys, ramped
        target = float(double(in.steer_right) * 0.0009765625 * double(steer_max) * double(mirror) + double(target));
        steer = lerp(steer, -target, k);
        if (std::fabs(double(steer)) < 1e-05) steer = 0.0f;
    } else if (mode == 2) {
        // a joystick axis read as keys: the value ramped (no steer right)
        steer = lerp(steer, target, k);
        if (std::fabs(double(steer)) < 1e-05) steer = 0.0f;
    }
    if (bumpy_front) {
        // Bumpy surface ('e') under a front wheel shakes the steering.
        const int h = pos_x + pos_z;
        const double shake = double(h & 0x3f) * 0.0008 * ((h & 1) == 0 ? 1.0 : -1.0);
        steer = float(safe_sqrt(1.0 - double(speed) / double(setup.maxspd)) * shake + double(steer));
        if (steer_max < std::fabs(steer)) steer = (steer < 0.0f ? -1.0f : 1.0f) * steer_max;
    }
    if ((0.0f < steer && probe[0].hit) || (steer < 0.0f && probe[2].hit) || crash_state == 1) steer = 0.0f;
    if (steer != 0.0f) {
        turn_radius = float(double(wheelbase) / std::tan(double(steer)));
        turn_rate = float(double(dt_) * double(speed) / double(turn_radius));
        yaw = turn_rate + yaw;
        int ax, az, bx, bz;
        rotate_xz(ax, az, chop(turn_radius), wheel[3].local_z, -yaw);
        rotate_xz(bx, bz, ax, az, -turn_rate);
        arc_dx = ax - bx;
        arc_dz = az - bz;
    } else {
        turn_radius = 0.0f;
        turn_rate = 0.0f;
    }
}

void Car::wheel_loads() {
    const float accel_load = float(double(speed - prev_speed) * 0.00175);
    const float corner_load = float(double(speed * speed) * 1.5e-09) * (turn_rate / dt_);
    int lift_sum = 0;
    for (size_t i = 0; i < 4; ++i) {
        CarWheel& w = wheel[i];
        const float lng = (i & 1) == 0 ? -accel_load : accel_load * 3.0f;
        const float lat = (i & 2) == 0 ? -corner_load : corner_load;
        if (std::fabs(w.load_lat) < std::fabs(lat / dt_)) {
            w.load_time = 0;
            w.load_lat = lat / dt_;
        }
        if (std::fabs(w.load_long) < std::fabs(lng / dt_)) {
            w.load_time = 0;
            w.load_long = lerp(w.load_long, lng / dt_, 0x3d);
        }
        const float load = w.load_lat + w.load_long;
        w.lift = chop(std::cos(double(w.load_time * 12.566370964f) + double(kPi)) * double(load));
        w.lift = std::clamp(w.lift, -18, 18);
        w.load_lat = pow_table(pow_row_, 0xf4 / 4) * w.load_lat;
        if (std::fabs(w.load_lat) < 2.0f) w.load_lat = 0.0f;
        w.load_long = pow_table(pow_row_, 0x11c / 4) * w.load_long;
        if (std::fabs(w.load_long) < 2.0f) w.load_long = 0.0f;
        w.load_time = dt_ + w.load_time;
        lift_sum += w.lift;
    }
    body_lift = lift_sum / 4;
    lean_roll = float(-std::atan(double(float(wheel[0].lift - wheel[2].lift)) / double(track_width)));
    lean_pitch = float(std::atan(double(float(wheel[2].lift - wheel[3].lift)) / double(wheelbase)));
}

void Car::update_skid(const CarInput& in) {
    bool skidding = false;
    if (crash_state != 0 || spin_state != 0) {
        // (the skid itself is worked out only when not crashing or spinning)
        skid_level = lerp(skid_level, skid, 0x50);
        if (skid_level < 10.0f) skid_level = 0.0f;
        // The skid noise keeps going while drifting; crash states from 3 up do not stop it.
        smoke_cue_ = 0.23 < std::fabs(double(drift_angle));
        if (smoke_cue_) skid_sound = true;
        else if (crash_state < 3) skid_sound = false;
        return;
    }
    if (braking == 0.0f || in.coasting) {
        const int sign = turn_rate < 0.0f ? -1 : 1;
        const int bumps = (int(wheel[0].bumpy) + int(wheel[2].bumpy)) * 1000 + (int(wheel[1].bumpy) + int(wheel[3].bumpy)) * 600;
        float force = float(double(bumps * sign) + double(speed) * double(speed) * double(turn_rate) * 0.0001 / double(dt_) *
                                                       double(surface_grip));
        const float pressed = float((double(brake) + 0.5) * double(force));
        if (std::fabs(force) <= grip_limit) {
            skid = 0.0f;
            skid_prev = 0.0f;
        } else if (pressed <= skid_brake_limit) {
            force = force <= 0.0f ? force + grip_limit : force - grip_limit;
            const float side = yaw + -kHalfPi;
            skid_prev = float(double(force) * 0.00015);
            if (1.539380443096161 < std::fabs(double(skid_prev)))
                skid_prev = float((force < 0.0f ? -1.0 : 1.0) * 1.539380443096161);
            skid = float(double(speed) * double(speed) / double(turn_radius) * (double(surface_grip) * 0.2));
            slip_a = float(std::sin(double(side)));
            slip_b = float(-std::cos(double(side)));
        } else {
            spin_state = 1;  // far over the limit: the car spins round (car_update_spin)
        }
    } else {
        braking = pow_table(pow_row_, 0x188 / 4) * braking;
        if (double(braking) * double(speed) < 2000.0) braking = 0.0f;
        const float strength = float(double(braking) * double(speed) / double(setup.maxspd));
        const int sign = turn_rate < 0.0f ? -1 : 1;
        skid_prev = lerp(skid_prev, float(double(sign) * double(strength) * double(dt_) * 7.0), 0x50);
        yaw = float(double(skid_prev) * 0.2 + double(yaw));
        skidding = true;
    }
    // value_lerp_toward(drift_angle, sqrt(|cos roll| * 2) * skid_prev, 0x5a)
    const float target = float(safe_sqrt(std::fabs(std::cos(double(roll))) * 2.0) * double(skid_prev));
    if (std::fabs(double(target) - double(drift_angle)) < 1.570796370506286)
        drift_angle = float(std::sin(double(drift_angle) - double(target)) * double(pow_table(pow_row_, 0x5a)) + double(target));
    else
        drift_angle = float((double(drift_angle) - double(target)) * double(pow_table(pow_row_, 0x5a)) + double(target));
    skid_level = lerp(skid_level, skid, 0x50);
    if (skid_level < 10.0f) skid_level = 0.0f;
    skid_sound = skidding || 0.23 < std::fabs(double(drift_angle));
    smoke_cue_ = skid_sound;
}

void Car::part_poses(const Model& model, const CarParts& cp, std::vector<PartPose>& out, bool advance, float lean) {
    out.assign(model.parts.size(), PartPose{});
    const int32_t lean_x = chop(double(lean_pitch) * lean * 1024.0 * 2.0 / 3.1415927410125732) & 0x7ff;
    const int32_t lean_z = chop(double(lean_roll) * lean * 1024.0 * 4.0 / 3.1415927410125732) & 0x7ff;
    for (int i : cp.body) {
        PartPose& p = out[size_t(i)];
        p.angles = true;
        p.ax = lean_x;
        p.az = lean_z;
        p.y = true;
        p.oy = model.parts[size_t(i)].offset[1] - body_lift;
    }
    // (FISTP after __CHP: truncated; the roll keeps even values)
    if (advance) wheel_roll = chop(double(wheel_roll) - double(speed) / 15.0) & 0x7fe;
    const int32_t steer_ay =
        steer_max != 0.0f ? chop(double(steer) * 1024.0 / (double(steer_max) * 1.5) / 3.141592741012573) & 0x7ff : 0;
    // car_sync_render_object: only the hubs (..x) roll; the tyres (..i) are modelled only
    // where they show below the body, so they keep still (the front ones steer)
    for (int i : cp.wheels) {
        PartPose& p = out[size_t(i)];
        p.angles = true;
        p.ax = model.parts[size_t(i)].name.back() == 'x' ? wheel_roll : 0;
    }
    for (int i : cp.steered) out[size_t(i)].ay = steer_ay;
}

void Car::update_spin() {
    // car_update_spin: state 1 starts a spin, a full turn of drift away from the way the car
    // was turning; states 2 and 4 then bring the drift back to 0 (3 rad/s, faster when large)
    if (spin_state == 1) {
        const int s = 0.0f > turn_rate ? 1 : -1;
        spin_state = int(float(s) + 3.0f);
        drift_angle = float(s) * 6.2831854820251465f + drift_angle;
    } else if (1 < spin_state) {
        const float dir = float(spin_state - 3);
        const float rate = float((double(std::fabs(drift_angle)) + 0.2) / 3.141592741012573);
        bool done = false;
        if (0.0f < dir) {
            drift_angle = drift_angle - dt_ * rate * 3.0f;
            if (drift_angle < 0.0f) done = true;
        }
        if (dir < 0.0f) {
            drift_angle = dt_ * rate * 3.0f + drift_angle;
            if (0.0f < drift_angle) done = true;
        }
        if (done) {
            drift_angle = 0.0f;
            spin_state = 0;
        }
    }
}

void Car::smoke_spawn() {
    if (smoke_timer < 0.05f) {
        smoke_timer = dt_ + smoke_timer;
        return;
    }
    smoke_timer = 0;
    // a puff for each rear wheel (wheel[1], wheel[3]), in the first free slots, scattered by
    // the low bits of the position and the frame counter
    size_t slot = 0;
    for (int w = 0; w < 4; w += 2) {
        while (slot < smoke.size() && smoke[slot].on) ++slot;
        if (slot >= smoke.size()) break;
        SmokePuff& p = smoke[slot];
        p.on = true;
        p.animation = 0;
        const int sign = (frame_counter & uint32_t(w)) == 0 ? 1 : -1;
        const int u = int(frame_counter & 0x3f);
        p.local_x = wheel[size_t(w) + 1].local_x + (pos_x & 7) * u * sign;
        p.local_z = wheel[size_t(w) + 1].local_z + (pos_z & 7) * u;
    }
}

void Car::smoke_update() {
    for (SmokePuff& p : smoke) {
        if (!p.on) continue;
        // turned with the car (yaw + drift, then pitch), at the car
        int ox, oz;
        rotate_xz(ox, oz, p.local_x, p.local_z, -(yaw + drift_angle));
        const float c = float(std::cos(double(pitch))), s = float(std::sin(double(pitch)));
        p.x = ox + pos_x;
        p.y = chop(double(float(oz) * s)) + pos_y;
        p.z = chop(double(float(oz) * c)) + pos_z;
        // obj_animate_step(dt * 1.5): through the frames in 2/3 s, then gone
        p.animation = chop(double(dt_ * 1.5f * 65535.0f) + double(p.animation));
        if (0x10000 <= p.animation) {
            p.animation -= 0x10000;
            p.on = false;
        }
    }
}

void Car::corner_probes(const Track& track) {
    const double cr = std::fabs(std::cos(double(roll))), cp = std::fabs(std::cos(double(pitch)));
    wall_contact = false;
    for (CarProbe& p : probe) {
        int ox, oz;
        rotate_xz(ox, oz, chop(double(p.local_x) * cr), chop(double(p.local_z) * cp), -yaw);
        p.x = pos_x + ox;
        p.z = pos_z + oz;
        p.hit = !ground_query(track, p.x, p.z, true).has_value();
        if (p.hit) wall_contact = true;
    }
}

void Car::resolve_corner_probes(const Track& track) {
    if (!wall_contact) return;
    for (CarProbe& p : probe) {
        if (!p.hit) {
            p.push_x = p.push_z = 0;
            p.heading = 0;
            continue;
        }
        const TrackSection* s = nearest_track_section(track, p.x, p.z);
        if (!s) continue;
        const int rx = p.x - s->x, rz = p.z - s->z;
        int lx, lz;
        rotate_xz(lx, lz, rx, rz, -s->heading);
        lx = (lx < 0 ? 1 : -1) * 30;
        int bx, bz;
        rotate_xz(bx, bz, lx, lz, s->heading);
        p.push_x = bx - rx;
        p.push_z = bz - rz;
        p.heading = s->heading;
    }
}

void Car::apply_wall_push(const Track& track) {
    if (!wall_contact) return;
    wall_push_x = wall_push_z = 0;
    for (const CarProbe& p : probe) {
        if (!p.hit) continue;
        if (std::abs(wall_push_x) < std::abs(p.push_x)) { wall_push_x = p.push_x; wall_heading = p.heading; }
        if (std::abs(wall_push_z) < std::abs(p.push_z)) { wall_push_z = p.push_z; wall_heading = p.heading; }
    }
    pos_x += wall_push_x;
    pos_z += wall_push_z;
    wheel_ground(track);
}

void Car::wheel_ground(const Track& track) {
    const double cr = std::fabs(std::cos(double(roll))), cp = std::fabs(std::cos(double(pitch)));
    bumpy_front = false;
    // (ours, WEIGHTY) a wheel past the road's edge, where a drift beside a wall swings it: there is
    // no ground there, and the original's wheel keeps the height it had, so that the rear hung in
    // the air while the road went down (shaken off by its rougher bounces off walls; WEIGHTY's
    // grinding holds the car there). It gets the road's height nearest to it towards the car's middle.
    auto edge_height = [&](int x, int z, int kept) {
        for (int k = 1; k <= impacts::kEdgeSteps; ++k) {
            const int px = x + (pos_x - x) * k / impacts::kEdgeSteps, pz = z + (pos_z - z) * k / impacts::kEdgeSteps;
            if (auto g = ground_query(track, px, pz)) return g->y;
        }
        return kept;
    };
    for (size_t i = 0; i < 4; ++i) {
        CarWheel& w = wheel[i];
        const int lx = chop(double(w.local_x) * cr), lz = chop(double(w.local_z) * cp);
        int ox, oz;
        rotate_xz(ox, oz, lx, lz, -(yaw + drift_angle));
        w.x = pos_x + ox;
        w.z = pos_z + oz;
        if (auto g = ground_query(track, w.x, w.z)) {
            w.ground_y = g->y;
            w.bumpy = g->surface == 'e';
            if ((i & 1) == 0 && w.bumpy) bumpy_front = true;
        } else if (weighty) {
            w.ground_y = edge_height(w.x, w.z, w.ground_y);
        }
        rotate_xz(ox, oz, lx, lz, -yaw);
        w.x2 = pos_x + ox;
        w.z2 = pos_z + oz;
        if (auto g = ground_query(track, w.x2, w.z2)) w.ground_y2 = g->y;
        else if (weighty) w.ground_y2 = edge_height(w.x2, w.z2, w.ground_y2);
    }
}

void Car::update_track_heading(const Track& track) {
    if (const TrackPoint* p = nearest_track_point(track, pos_x, pos_z)) track_heading = p->heading;
    if (!wall_contact || crash_state != 0) return;
    const float hit = float(std::fabs(std::sin(double(yaw) + double(wall_heading))));
    float diff = std::fabs(yaw - track_heading);
    while (kPi < diff) diff += -kPi;
    if (kHalfPi < diff) diff = kPi - diff;
    diff = diff / kHalfPi;
    // too fast into the wall: crash (not tunnels and the like, surface_render_flag != 0)
    if (double(slide_threshold) < double(speed) * double(diff) && surface_render_flag == 0) set_state(2);
    else if (!weighty) wall_sound = true;
    if (weighty) {
        weighty_wall();
        return;
    }
    // (an int sum of squares; no guard against 0, as the original)
    const float len = float(safe_sqrt(double(wall_push_x * wall_push_x + wall_push_z * wall_push_z)));
    impact_vel_x = float(double(wall_push_x) / double(len));
    impact_vel_z = float(double(wall_push_z) / double(len));
    impact_timer = float(std::pow(double(hit), 4.0) * double(speed * 2.0f) + 2000.0);
    if (5000.0f < impact_timer) impact_timer = 5000.0f;
    speed = float(double(speed) - double(speed) * 0.9 * double(hit));
    if (speed <= 0.0f) speed = 0.0f;
    yaw_rate = float(double(int(probe[2].hit) - int(probe[0].hit)) * double(hit) * 5.0);
    braking = 0.0f;
    skid_prev = 0.0f;
    skid = 0.0f;
    if (spin_state == 0) drift_angle = 0.0f;
}

void Car::add_impulse(float dvx, float dvz) {
    // (ours, WEIGHTY) along the heading to the speed, which never goes below 0 (the rest of a
    // push backwards stays a shove); across it to the shove.
    const double fx = std::sin(double(yaw)), fz = -std::cos(double(yaw));
    const double along = double(dvx) * fx + double(dvz) * fz;
    double sx = double(dvx) - along * fx, sz = double(dvz) - along * fz;
    double s = double(speed) + along;
    if (s < 0.0) {
        sx += s * fx;
        sz += s * fz;
        s = 0.0;
    }
    speed = float(s);
    shove_x = float(double(shove_x) + sx);
    shove_z = float(double(shove_z) + sz);
}

void Car::weighty_shove() {
    // (ours, WEIGHTY) the shove moves the car, keeping the fractions of a unit, and the tyres
    // wear it off at a constant rate (sliding friction).
    const double dx = double(shove_x) * dt_ + double(shove_rem_x), dz = double(shove_z) * dt_ + double(shove_rem_z);
    const int ix = chop(dx), iz = chop(dz);
    pos_x += ix;
    pos_z += iz;
    shove_rem_x = float(dx - ix);
    shove_rem_z = float(dz - iz);
    const double len = std::sqrt(double(shove_x) * shove_x + double(shove_z) * shove_z);
    // a knock from another car: the tyres straighten the car up again (a damped spring), so that a
    // touch on a rear quarter wags the tail and does not steer the car across the road
    if (knock_yaw != 0.0f || knock_rate != 0.0f) {
        const double w = (double(knock_rate) - double(knock_yaw) * impacts::kKnockSpring * dt_) / (1.0 + impacts::kKnockDamp * dt_);
        const double turn = w * dt_;
        yaw = float(double(yaw) + turn);
        knock_yaw = float(double(knock_yaw) + turn);
        knock_rate = float(w);
        if (std::fabs(knock_yaw) < 1e-4f && std::fabs(knock_rate) < 1e-3f) knock_yaw = knock_rate = 0.0f;
    }
    const double decel = std::max(6000.0, double(grip_limit) * double(impacts::kShoveGrip)) * dt_;
    if (len <= decel) {
        shove_x = shove_z = 0.0f;
        shove_rem_x = shove_rem_z = 0.0f;
    } else {
        const double k = (len - decel) / len;
        shove_x = float(shove_x * k);
        shove_z = float(shove_z * k);
    }
}

void Car::weighty_wall() {
    // (ours, WEIGHTY) the wall pushes back at the probes that hit it, as an impulse on the car
    // (unit mass, a box's inertia) against a wall that does not move.
    const double len = std::sqrt(double(wall_push_x) * wall_push_x + double(wall_push_z) * wall_push_z);
    if (len <= 0.0) return;
    impacts::Contact c;
    c.nx = -double(wall_push_x) / len;  // from the car into the wall
    c.nz = -double(wall_push_z) / len;
    int n = 0;
    for (const CarProbe& p : probe)
        if (p.hit) {
            c.cx += p.x;
            c.cz += p.z;
            ++n;
        }
    if (n == 0) return;
    c.cx /= n;
    c.cz /= n;
    impacts::Body me, wall;
    me.x = pos_x;
    me.z = pos_z;
    me.yaw = yaw;
    me.vx = double(speed) * std::sin(double(yaw)) + shove_x;
    me.vz = -double(speed) * std::cos(double(yaw)) + shove_z;
    me.w = yaw_rate;
    me.inv_i = impacts::inverse_inertia(probe[0].local_z, probe[1].local_z, std::abs(track_width) * 0.5 + impacts::kBodyMargin);
    wall.x = c.cx;
    wall.z = c.cz;
    wall.inv_m = 0.0;
    const double vx0 = me.vx, vz0 = me.vz;
    const double jn = impacts::resolve(me, wall, c, impacts::kWallRestitution, impacts::kWallFriction);
    if (jn <= 0.0) return;
    // never left pressed into the wall: away from it at kWallMinBounce at least
    // (scaled by how steep the hit is, so that rubbing along a wall stays a grind)
    const double steep = std::fabs(std::sin(double(yaw) + double(wall_heading)));
    const double away = -(me.vx * c.nx + me.vz * c.nz), least = impacts::kWallMinBounce * steep;
    if (away < least) {
        me.vx -= (least - away) * c.nx;
        me.vz -= (least - away) * c.nz;
    }
    const float speed0 = speed;
    add_impulse(float(me.vx - vx0), float(me.vz - vz0));
    // the bodywork on the wall scrubs speed off as well (none when rubbing along it); but never
    // less is kept than the original keeps (1 - 0.9 steep: a tenth head-on): at 0 the gearbox
    // would drop to neutral and the start's wheelspin (crash state 5) would hold the car there
    speed = float(double(speed) * std::max(0.0, 1.0 - impacts::kWallScrub * steep));
    speed = std::max(speed, float(double(speed0) * (1.0 - 0.9 * steep)));
    // and a nose-on hit turns the car towards the race's way along the track, as the driver
    // would (the impulse alone has no turn in it when it goes through the middle); a car
    // already going the wrong way (past 150 degrees) is turned to the nearer way. At least this
    // fast, whatever the wall's push and the turn the car had did to it.
    double d = std::remainder(double(track_heading) - double(yaw), double(kTwoPi));  // (-pi, pi]
    if (std::fabs(d) > 5.0 * kPi / 6.0) d = std::remainder(d, double(kPi));
    // (a crash points the car along the track itself: no turn then)
    const double turn = crash_state == 2 ? 0.0 : std::clamp(d * impacts::kWallAlign, -impacts::kWallTurnMax, impacts::kWallTurnMax) * steep;
    if (crash_state == 2) me.w = 0.0;
    if (turn > 0.0) me.w = std::max(me.w, turn);
    else if (turn < 0.0) me.w = std::min(me.w, turn);
    yaw_rate = float(me.w);
    knock_yaw = knock_rate = 0.0f;  // (the wall has the last word on the heading)
    if (jn > impacts::kSoundImpulse) wall_sound = crash_state == 0;
    if (jn > 1500.0) {
        // a real knock upsets the car, as the original's every wall contact
        braking = 0.0f;
        skid_prev = 0.0f;
        skid = 0.0f;
        if (spin_state == 0) drift_angle = 0.0f;
    }
}

void Car::weighty_unstick(const Track& track, float speed_in) {
    // (ours, WEIGHTY) The road's edge is made of pieces, and where they bend or meet in a corner the
    // car could stay for good: the wall takes each frame what the engine gave, and the turn towards
    // the track's way is over while that way still points into the wall. After kStuckTime at the
    // wall with the throttle open and hardly moving, the driver finds the way out: the heading
    // nearest to the track's that has road in front, and the wall takes no more speed.
    since_wall = wall_contact ? 0.0f : since_wall + dt_;
    if (since_wall > impacts::kStuckApart || speed > impacts::kStuckSpeed || crash_state != 0 || spin_state != 0) {
        stuck_time = 0.0f;
        return;
    }
    if (throttle <= 0.0f) return;
    stuck_time += dt_;
    if (stuck_time < impacts::kStuckTime) return;
    const double half = std::abs(track_width) * 0.5 + impacts::kBodyMargin;
    // how far there is road ahead, for the car's middle and (from its nose on) its sides
    auto clear = [&](double heading) {
        const double s = std::sin(heading), c = std::cos(heading);
        for (int d = impacts::kEscapeStep; d <= impacts::kEscapeLook; d += impacts::kEscapeStep)
            for (const int side : {0, -1, 1}) {
                if (side != 0 && d < -probe[0].local_z) continue;
                const double across = side * half;
                if (!ground_query(track, pos_x + chop(s * d + c * across), pos_z + chop(-c * d + s * across), true)) return d - impacts::kEscapeStep;
            }
        return impacts::kEscapeLook;
    };
    double way = track_heading;
    int most = -1;
    for (int i = 0; i <= 2 * impacts::kEscapeTurns && most < impacts::kEscapeLook; ++i) {
        // 0, then one step to each side, two steps, ...: of the same turn, the nearer to the car's heading first
        const double turn = double((i + 1) / 2) * kPi / impacts::kEscapeTurns;
        const double near_side = std::remainder(double(yaw) - double(track_heading), double(kTwoPi)) < 0.0 ? -1.0 : 1.0;
        const double heading = double(track_heading) + ((i & 1) != 0 ? near_side : -near_side) * turn;
        const int room = clear(heading);
        if (room > most) most = room, way = heading;
    }
    const double d = std::remainder(way - double(yaw), double(kTwoPi));
    yaw_rate = float(std::clamp(d * impacts::kWallAlign, -impacts::kEscapeTurnMax, impacts::kEscapeTurnMax));
    speed = std::max(speed, speed_in);
    if (!wall_contact) return;
    // Where roads part, the nearest piece of edge can be the other road's, and it pushes the car
    // back along its own: not that way, but off the side that touches.
    const double s = std::sin(way), c = std::cos(way);
    const double back = double(wall_push_x) * s - double(wall_push_z) * c;
    if (back >= 0.0) return;
    const int side = int(probe[0].hit) + int(probe[1].hit) - int(probe[2].hit) - int(probe[3].hit);  // (> 0: its left)
    const double off = side > 0 ? impacts::kEscapeAside : side < 0 ? -impacts::kEscapeAside : 0.0;
    const int x = pos_x + chop(c * off - back * s), z = pos_z + chop(s * off + back * c);
    if (!ground_query(track, x, z, true)) return;
    pos_x = x;
    pos_z = z;
    wheel_ground(track);
}

void Car::update_bumpers() {
    rotate_xz(front_x, front_z, 0, front_local_z, -yaw);
    rotate_xz(rear_x, rear_z, 0, rear_local_z, -yaw);
    front_x += pos_x;
    front_z += pos_z;
    rear_x += pos_x;
    rear_z += pos_z;
}

void Car::crash_update(const Track& track) {
    switch (crash_state) {
    case 2:
        crash_state = 1;
        crash_sound = true;
        speed = float(double(speed) * 0.6);
        if (const TrackPoint* p = nearest_track_point(track, pos_x, pos_z)) yaw = p->heading;
        crash_bounce = 3000.0f;
        crash_bounce_count = 0;
        crash_roll_rate = crash_pitch_rate = 12.0f;
        drift_angle = body_roll_ofs = body_pitch_ofs = 0.0f;
        body_ofs_y = 0;
        spin_state = 0;
        [[fallthrough]];
    case 1:
        body_ofs_y = chop(double(crash_bounce * dt_) + double(body_ofs_y));
        crash_bounce = crash_bounce - dt_ * 6000.0f;
        crash_pitch_rate = pow_table(pow_row_, 0x184 / 4) * crash_pitch_rate;
        body_pitch_ofs = crash_pitch_rate * dt_ + body_pitch_ofs;
        crash_roll_rate = pow_table(pow_row_, 0x184 / 4) * crash_roll_rate;
        body_roll_ofs = crash_roll_rate * dt_ + body_roll_ofs;
        if (body_ofs_y < 1) {
            smoke_spawn();
            ++crash_bounce_count;
            body_ofs_y = 0;
            crash_bounce = float(-(double(crash_bounce) * 0.4));
            body_roll_ofs = body_pitch_ofs = 0.0f;
            crash_roll_rate = (crash_bounce_count & 1) == 0 ? 0.6f : -0.6f;
            crash_pitch_rate = -1.0f;  // -0x40800000 as float bits
        }
        if (3 < crash_bounce_count) crash_state = 0;
        break;
    case 5:
        if (gear != 0) {
            skid_sound = true;
            cam_shake_x ^= 0x1f;
            yaw = float(double(steer) * 0.3 + double(yaw));
            smoke_spawn();
        }
        break;
    case 6:
        cam_shake_x = 0;
        crash_state = 0;
        break;
    default:
        break;
    }
}

void Car::load_player_car(const uint8_t* p) {
    auto f = [&](size_t o) { return rd_f32(p, o); };
    auto i = [&](size_t o) { return rd_i32(p, o); };
    arc_dx = i(0x1c); arc_dz = i(0x24);
    wall_contact = i(0x40) != 0; wall_push_x = i(0x44); wall_push_z = i(0x4c);
    wall_heading = f(0x50);
    for (size_t k = 0; k < 4; ++k) {
        const size_t b = 0x54 + k * 0x2c;
        probe[k].local_x = i(b); probe[k].local_z = i(b + 8);
        probe[k].x = i(b + 0xc); probe[k].z = i(b + 0x14);
        probe[k].hit = i(b + 0x18) != 0;
        probe[k].push_x = i(b + 0x1c); probe[k].push_z = i(b + 0x24);
        probe[k].heading = f(b + 0x28);
    }
    steer = f(0x108); steer_max = f(0x10c); braking = f(0x110); brake = f(0x114);
    body_pitch_ofs = f(0x124); drift_angle = f(0x128); body_roll_ofs = f(0x12c); body_ofs_y = i(0x134);
    track_heading = f(0x13c); gear_latch = i(0x140) != 0; throttle = f(0x144);
    crash_state = i(0x148); crash_bounce = f(0x14c); crash_bounce_count = i(0x150); spin_state = i(0x170);
    crash_pitch_rate = f(0x154); crash_roll_rate = f(0x15c);
    rpm_per_speed = f(0x174); engine_drag = f(0x178); brake_decel = f(0x17c); slide_threshold = f(0x180);
    grip_limit = f(0x184); skid_brake_limit = f(0x188); max_accel = f(0x18c); brake_skid_limit = f(0x190);
    for (size_t k = 0; k < 4; ++k) {
        const size_t b = 0x194 + k * 0x54;
        CarWheel& w = wheel[k];
        w.x = i(b); w.y = i(b + 4); w.z = i(b + 8);
        w.x2 = i(b + 0xc); w.y2 = i(b + 0x10); w.z2 = i(b + 0x14);
        w.local_x = i(b + 0x18); w.local_z = i(b + 0x20);
        w.ground_y = i(b + 0x24); w.ground_y2 = i(b + 0x28); w.bumpy = i(b + 0x2c) != 0;
        w.load_time = f(b + 0x30); w.lift = i(b + 0x34); w.load_lat = f(b + 0x38); w.load_long = f(b + 0x40);
    }
    track_width = i(0x2e4); wheelbase = i(0x2ec); bumpy_front = i(0x2f0) != 0;
    turn_rate = f(0x2f4); turn_radius = f(0x2f8);
    setup.animation = i(0x470 + 0x0c); setup.maxspd = f(0x470 + 0x10); setup.maxrpm = f(0x470 + 0x14);
    setup.grip = f(0x470 + 0x18); setup.accel = f(0x470 + 0x1c); setup.shiftmode = i(0x470 + 0x20);
    setup.n_shifts = i(0x470 + 0x24);
    for (size_t k = 0; k < 6; ++k) setup.sh_rap[k] = f(0x470 + 0x28 + 4 * k);
    pos_x = i(0x4b0); pos_y = i(0x4b4); pos_z = i(0x4b8); body_lift = i(0x4c0);
    pitch = f(0x4c8); yaw = f(0x4cc); roll = f(0x4d0); ground_pitch = f(0x4d4); ground_roll = f(0x4dc);
    lean_pitch = f(0x4e0); lean_roll = f(0x4e8); ground_y = i(0x4ec);
    skid_prev = f(0x4f0); skid = f(0x4f4); skid_level = f(0x4fc); slip_a = f(0x500); slip_b = f(0x508);
    speed = f(0x50c); speed_limit = f(0x510); yaw_rate = f(0x548); impact_timer = f(0x54c);
    impact_vel_x = f(0x550); impact_vel_z = f(0x558); prev_speed = f(0x588);
    surface_grip = f(0x670); engine_rpm = f(0x7a8); gear = i(0x7ac);
    front_local_z = probe[2].local_z + (probe[3].local_z - probe[2].local_z) / 4;
    rear_local_z = probe[3].local_z + (probe[2].local_z - probe[3].local_z) / 4;
    collision_radius = std::abs((front_local_z - rear_local_z) / 2);
}

void Car::body_from_wheels() {
    int ground_sum = 0, y_sum = 0;
    for (CarWheel& w : wheel) {
        w.y = w.ground_y;
        w.y2 = w.ground_y2;
        if (w.bumpy) {
            const int h = w.x + w.z;
            w.y += ((h & 2) == 0 ? 1 : -1) * (h & 0xf);
        }
        ground_sum += w.ground_y;
        y_sum += w.y;
    }
    ground_y = ground_sum / 4;
    pos_y = y_sum / 4;
    roll = float(-std::atan(double(float(wheel[0].y - wheel[2].y)) / double(track_width)));
    pitch = float(std::atan(double(float(wheel[2].y - wheel[3].y)) / double(wheelbase)));
    ground_roll = float(-std::atan(double(float(wheel[0].y2 - wheel[2].y2)) / double(track_width)));
    ground_pitch = float(std::atan(double(float(wheel[2].y2 - wheel[3].y2)) / double(wheelbase)));
}

namespace {
struct ViewDef {
    int mode, viewport, hud;
};
constexpr ViewDef kViews[4] = {{0, 200, 2}, {0, 132, 1}, {1, 200, 2}, {9, 200, 2}};
} // namespace

void ViewCamera::select(int v) {
    if (v < 0 || v > 3 || v == view) return;
    old_view_ = view;
    view = v;
    pending_viewport_ = kViews[v].viewport;
    pending_hud_ = kViews[v].hud;
    // camera_handle_view_keys: the full-height view and the gauges during the blend.
    viewport = 200;
    if (hud_view == 1) hud_view = 2;
    // (ours) Into the cockpit without the blend: the dashboard comes only at the blend's end, which
    // the last of the way draws out to over two seconds, the car already gone from the picture.
    cut_ = v == 1;
    if (cut_) blending_ = false;
    start_blend_ = !cut_;
}

void ViewCamera::set(int v) {
    if (v < 0 || v > 3) return;
    view = v;
    viewport = pending_viewport_ = kViews[v].viewport;
    hud_view = pending_hud_ = kViews[v].hud;
    blending_ = start_blend_ = cut_ = false;
}

void ViewCamera::base(const Car& car, int camera_hi, float frame_time, int pow_row, float& p, float& yw, float& r,
                      int& cx, int& cy, int& cz) {
    const int mode = kViews[view].mode;
    if (mode == 0) {
        // camera_mode_chase: on the car at camera height.
        p = car.pitch + car.lean_pitch;
        yw = car.yaw + car.drift_angle;
        r = car.lean_roll * 3.0f + car.roll;
        cx = car.pos_x + car.cam_shake_x;
        cy = car.setup.wheel_y + car.pos_y + car.body_lift + camera_hi;  // wheel_susp[1]: a wheel part height
        cz = car.pos_z;
        car_visible = false;
        return;
    }
    chase_.update(car, frame_time, pow_row, mode == 1 ? 1 : 9);
    p = chase_.pitch; yw = chase_.yaw; r = chase_.roll;
    cx = chase_.x; cy = chase_.y; cz = chase_.z;
    car_visible = true;
}

void ViewCamera::update(const Car& car, int camera_hi, float frame_time, int pow_row) {
    float p, yw, r;
    int cx, cy, cz;
    if (start_blend_) {
        // camera_handle_view_keys: the old view's camera for this frame (camera_update_view
        // before the switch), then the new one; camera_interpolate blends from the difference.
        float op, oyw, orl;
        int ox, oy, oz;
        const int new_view = view;
        view = old_view_;
        base(car, camera_hi, frame_time, pow_row, op, oyw, orl, ox, oy, oz);
        view = new_view;
        chase_.snap = true;
        base(car, camera_hi, frame_time, pow_row, p, yw, r, cx, cy, cz);
        off_pos_[0] = ox - cx; off_pos_[1] = oy - cy; off_pos_[2] = oz - cz;
        off_angle_[0] = op - p; off_angle_[1] = oyw - yw; off_angle_[2] = orl - r;
        start_blend_ = false;
        blending_ = true;
    } else {
        base(car, camera_hi, frame_time, pow_row, p, yw, r, cx, cy, cz);
    }
    if (cut_) {
        cut_ = false;
        viewport = pending_viewport_;
        hud_view = pending_hud_;
        for (float& a : off_angle_) a = 0;
        for (int& o : off_pos_) o = 0;
    }
    if (blending_) {
        for (float& a : off_angle_) {
            float d = a;
            while (d > kPi) d -= kTwoPi;
            while (d < -kPi) d += kTwoPi;
            a = d * pow_table(pow_row, 0x19);  // angle_lerp_toward(offset, 0, 0x19)
        }
        for (int& o : off_pos_) o = chop(double(o) * pow_table(pow_row, 0x168 / 4));
        const float settle = frame_time * 200.0f;
        if (std::cos(off_angle_[0]) > 0.99995 && std::cos(off_angle_[1]) > 0.99995 && std::cos(off_angle_[2]) > 0.99995 &&
            float(std::abs(off_pos_[0])) < settle && float(std::abs(off_pos_[1])) < settle && float(std::abs(off_pos_[2])) < settle) {
            blending_ = false;
            viewport = pending_viewport_;
            hud_view = pending_hud_;
            off_angle_[0] = off_angle_[1] = off_angle_[2] = 0;
            off_pos_[0] = off_pos_[1] = off_pos_[2] = 0;
        }
    }
    pitch = p + off_angle_[0];
    yaw = yw + off_angle_[1];
    roll = r + off_angle_[2];
    x = cx + off_pos_[0];
    y = cy + off_pos_[1];
    z = cz + off_pos_[2];
}

void ChaseCamera::update(const Car& car, float frame_time, int pow_row, int view) {
    (void)frame_time;
    int height = 300, dist = 1300;
    float pitch_target = car.ground_pitch + 6.094689917564392f;
    if (view == 9) { dist = 1700; pitch_target = car.ground_pitch + 6.157521772384643f; }
    if (view == 6) { height = 100; dist = 1400; pitch_target = car.ground_pitch + 6.157521772384643f; }
    auto angle_lerp = [&](float& v, float target, int k) {
        // angle_lerp_toward: the short way round, result kept in 0..2pi
        float d = v - target;
        while (d > kPi) d -= kTwoPi;
        while (d < -kPi) d += kTwoPi;
        v = d * pow_table(pow_row, k) + target;
        if (v < 0.0f) v += kTwoPi;
        if (kTwoPi <= v) v += -kTwoPi;
    };
    const int y_target = chop(double(float(car.pos_y + height)) - std::sin(double(pitch)) * double(dist));
    if (snap) {
        y = y_target;
        yaw = car.yaw;
        roll = car.roll;
        pitch = pitch_target;
        snap = false;
    } else {
        // float_to_int_store(&cam.y, target, EBX): EBX is the snap flag, 0 here, so the height
        // follows with pow_table index 0 (quickly), not 0x51 like the angles.
        y = chop((double(y) - double(y_target)) * pow_table(pow_row, 0) + double(y_target));
        angle_lerp(yaw, car.yaw, 0x51);
        angle_lerp(roll, car.ground_roll, 0x51);
        angle_lerp(pitch, pitch_target, 0x51);
    }
    const double horiz = std::cos(double(pitch)) * double(dist);
    x = chop(double(car.pos_x) - std::sin(double(yaw)) * horiz);
    z = chop(std::cos(double(yaw)) * horiz + double(car.pos_z));
}

} // namespace scr
