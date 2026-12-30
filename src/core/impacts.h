#pragma once
// (ours) WEIGHTY collisions: OPTIONS > COLLISIONS, off by default. Not in the original.
//
// The original's impacts are fixed shunts: a wall takes up to 90% of the speed and throws the
// car back along the push at 2000..5000 units/s, a CPU car is moved out of the overlap and the
// faster of two CPU cars drops to their average speed, whatever the angle or the masses. With
// WEIGHTY on, walls and cars are rigid boxes in the ground plane with equal mass and a box's
// moment of inertia, and an impact is an impulse at the contact point (as in any rigid-body
// solver, in the spirit of Ridge Racer Type 4's ResolveCarCollisions, which also moves the car
// out of the other's footprint and shares the speeds by the angle between them):
//   - the velocity along the contact normal is turned round with a little restitution, so a
//     straight hit stops a car and a glancing one hardly slows it;
//   - friction along the contact is limited by the normal impulse (Coulomb), so cars rubbing
//     side by side, or along a wall, grind instead of bouncing off;
//   - momentum is kept between cars: a car hit from behind is pushed on, the one behind slows;
//   - an off-centre impulse turns the car (yaw), a hard one spins a CPU car out.
// A change of velocity goes to the car's speed along its heading and the rest to a sideways
// shove that the tyres wear off. The driving model itself (engine, grip, steering, skids) is
// not touched; with WEIGHTY off none of this runs and the physics stay the original's to the bit.
//
// Units: map units and seconds; 1 m is about 212 units (the HUD's km/h is speed * 0.017).

#include <array>
#include <vector>

namespace scr {
struct Model;
}

namespace scr::impacts {

// A car's outline from above (x, z in the car, convex, anticlockwise, at most kOutlinePoints):
// the hull of the body parts' (fauto, rauto, MV_mauto, fai) vertices in the lower kOutlineBand
// of the body's height (wheel_y tells which end is the bottom), near the wheels (MAP4's cars
// carry their headlights' light on the road in fauto). Empty: none found.
constexpr int kOutlinePoints = 16;
constexpr double kOutlineBand = 0.6;
constexpr double kOutlineSide = 250.0;      // the body reaches at most this far past the wheels across (units)
constexpr double kOutlineOverhang = 450.0;  // and to the front and rear
std::vector<std::array<int, 2>> body_outline(const Model& car, int wheel_y);

constexpr double kCarRestitution = 0.15;    // car against car
constexpr double kCarFriction = 0.35;       // their rubbing (Coulomb, times the normal impulse)
constexpr double kWallRestitution = 0.1;
constexpr double kWallFriction = 0.5;
constexpr int kEdgeSteps = 8;               // looks for the road from a wheel past its edge to the car's middle
constexpr double kWallScrub = 0.7;          // and the speed scrubbed off on top, times the steepness (bodywork on the wall)
constexpr double kWallMinBounce = 900.0;    // units/s at least away from a wall after a hit (times the steepness)
constexpr double kWallAlign = 6.0;          // yaw rate a radian off the track's way, on a steep hit (at least)
constexpr double kWallTurnMax = 5.0;        // and at most that (the original's sharpest is about 4.7)
// A car held in a bend or corner of the road's edge (Car::weighty_unstick):
constexpr float kStuckApart = 0.5f;         // s without a contact: not held
constexpr float kStuckSpeed = 2500.0f;      // faster than this: neither
constexpr float kStuckTime = 0.4f;          // s held, with the throttle open, before it is turned to the way out
constexpr int kEscapeLook = 1800, kEscapeStep = 150;  // units of road wanted ahead, looked at this often
constexpr int kEscapeTurns = 18;            // half a turn in so many steps
constexpr double kEscapeTurnMax = 2.5;      // rad/s
constexpr double kEscapeAside = 30.0;       // units off the edge beside it, a frame
constexpr double kInertiaScale = 1.3;       // times a uniform box's (a car's mass is towards its ends)
constexpr double kBodyMargin = 40.0;        // the body past the wheel centres, each side
// Car against car the tyres hold the yaw far more than a free box would: a touch on a rear
// quarter nudges the car instead of swinging it across the road.
constexpr double kCarYawPlayer = 0.25;      // times the box's 1 / inertia for the player
constexpr double kCarYawCpu = 0.5;          // and for a CPU car (its driver catches the rest)
constexpr double kMaxYawKick = 0.6;         // rad/s a car contact adds to the player's yaw rate at most, a frame
constexpr double kMaxContactYaw = 1.0;      // and contacts take it no further than this (rad/s)
constexpr double kKnockSpring = 60.0;       // the tyres straightening the player's car after a contact (rad/s^2 a radian)
constexpr double kKnockDamp = 12.0;         // and damping it (1/s)
constexpr double kKnockMax = 0.2;           // radians off its heading at which contacts turn it no further
constexpr double kSlop = 2.0;               // overlap left alone (units)
constexpr double kMaxSeparation = 120.0;    // overlap taken out at most per frame (a car left inside a spinning one eases out)
constexpr float kShoveGrip = 0.6f;          // shove worn off at this times the car's grip limit (units/s^2)
constexpr float kCpuShoveDecel = 9000.0f;   // and the CPU cars' (they have no grip of their own)
constexpr float kCpuRecoverDelay = 1.5f;    // s after a contact before a CPU car steers back to its line
constexpr float kCpuRecoverRate = 1.2f;     // of its offset a second, at most kCpuRecoverSpeed
constexpr float kCpuRecoverSpeed = 1500.0f;
constexpr float kCpuOffRoadRecover = 4000.0f;  // back to the line at once when the road bends away under it,
constexpr float kCpuOffRoadHold = 0.3f;        // and for this long after (s), so that it does not flicker
constexpr float kCpuYawSpring = 30.0f;      // the CPU driver catching a slide (rad/s^2 a radian)
constexpr float kCpuSpinOut = 1.1f;         // radians off the line: the CPU car spins out
constexpr float kCpuAvoidSpeed = 2500.0f;   // how fast a CPU car steers round the slower player
constexpr double kSoundImpulse = 300.0;     // the crash sound from this normal impulse (units/s) up

// A car in the ground plane: its outline (car coordinates; forward is -z), or without one a box
// from front (negative) to rear along the car and from -half_w to half_w across. It turns about
// (x, z), its position.
struct Body {
    double x = 0, z = 0, yaw = 0;
    double front = 0, rear = 0, half_w = 0;
    const std::vector<std::array<int, 2>>* outline = nullptr;
    double vx = 0, vz = 0, w = 0;   // velocity and yaw rate (rad/s)
    double inv_m = 1, inv_i = 0;
};

// The inverse moment of inertia of a car of unit mass with this box.
double inverse_inertia(double front, double rear, double half_w);

// rotate_xz's frame: forward (sin yaw, -cos yaw), right (cos yaw, sin yaw) = d forward / d yaw.
// A point r from the centre moves at w * perp(r) = w * (-r.z, r.x) when the car turns.
inline double cross(double rx, double rz, double px, double pz) { return -rz * px + rx * pz; }

struct Contact {
    double nx = 0, nz = 0;  // unit normal from a to b
    double depth = 0;       // overlap along it
    double cx = 0, cz = 0;  // contact point
};
// The extents of an outline: front (min z), rear (max z) and half width (largest |x|).
void outline_extents(const std::vector<std::array<int, 2>>& o, double& front, double& rear, double& half_w);
// Separating-axis test of the two outlines (or boxes); true with the contact when they overlap.
bool find_contact(const Body& a, const Body& b, Contact& c);

// The impulse at contact c between a and b (b may have inv_m = inv_i = 0: a wall), applied to
// their velocities and yaw rates. Returns the normal impulse (0: they were parting).
double resolve(Body& a, Body& b, const Contact& c, double restitution, double friction);

} // namespace scr::impacts
