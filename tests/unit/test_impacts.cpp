#include "testing.h"

#include "core/archive.h"
#include "core/car.h"
#include "core/dtr.h"
#include "core/gamedata.h"
#include "core/impacts.h"
#include "core/model3d.h"
#include "core/opponent.h"
#include "core/sim_clock.h"
#include "core/track.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace im = scr::impacts;

// a car facing yaw (forward is (sin yaw, -cos yaw)), 900 long, 500 wide
im::Body car_at(double x, double z, double yaw, double speed) {
    im::Body b;
    b.x = x;
    b.z = z;
    b.yaw = yaw;
    b.front = -500;
    b.rear = 400;
    b.half_w = 250;
    b.vx = speed * std::sin(yaw);
    b.vz = -speed * std::cos(yaw);
    b.inv_i = im::inverse_inertia(b.front, b.rear, b.half_w);
    return b;
}

double angular_momentum(const im::Body& b) {
    // about the origin, unit mass: r x v (in perp's sense) + I w
    return im::cross(b.x, b.z, b.vx, b.vz) + b.w / b.inv_i;
}

} // namespace

TEST_CASE("impacts: boxes apart have no contact") {
    const im::Body a = car_at(0, 0, 0, 0), b = car_at(600, 0, 0, 0);
    im::Contact c;
    CHECK(!im::find_contact(a, b, c));
    CHECK(im::find_contact(a, car_at(480, 0, 0, 0), c));
    CHECK(std::fabs(c.nx - 1.0) < 1e-9);  // from a to b, across
    CHECK(std::fabs(c.depth - 20.0) < 1e-6);
}

TEST_CASE("impacts: a car hit from behind is pushed on and momentum is kept") {
    // a at 10000 units/s runs into b at 5000 ahead of it (forward is -z at yaw 0)
    im::Body a = car_at(0, 0, 0, 10000), b = car_at(0, -880, 0, 5000);
    im::Contact c;
    REQUIRE(im::find_contact(a, b, c));
    CHECK(c.nz < -0.99);
    const double p0 = a.vz + b.vz, l0 = angular_momentum(a) + angular_momentum(b);
    CHECK(im::resolve(a, b, c, im::kCarRestitution, im::kCarFriction) > 0.0);
    CHECK(std::fabs((a.vz + b.vz) - p0) < 1e-6);
    CHECK(std::fabs(angular_momentum(a) + angular_momentum(b) - l0) < 1e-3);
    CHECK(-b.vz > 7000.0);   // b goes faster
    CHECK(-a.vz < 8000.0);   // a slower, but on
    CHECK(-a.vz > 6000.0);
    CHECK(std::fabs(-b.vz - -a.vz - 5000.0 * im::kCarRestitution) < 1e-6);  // they part at e times the closing speed
    CHECK(std::fabs(a.w) < 1e-9);  // straight on: no turn
}

TEST_CASE("impacts: cars side by side grind without losing much speed") {
    // a leans into b at 300 units/s while both run at 12000
    im::Body a = car_at(0, 0, 0, 12000), b = car_at(495, -100, 0, 12000);
    a.vx = 300;
    im::Contact c;
    REQUIRE(im::find_contact(a, b, c));
    CHECK(c.nx > 0.99);
    im::resolve(a, b, c, im::kCarRestitution, im::kCarFriction);
    CHECK(-a.vz > 12000.0 * 0.98);
    CHECK(-b.vz > 12000.0 * 0.98);
    CHECK(b.vx > 0.0);  // b is pushed away
    CHECK(a.vx < 300.0);
}

TEST_CASE("impacts: a glancing wall hit keeps the speed, a straight one stops the car") {
    im::Body wall;
    wall.inv_m = 0;
    // a wall to the right (+x), the car at 5 degrees into it at 15000; contact at its front right corner
    const double yaw = 5.0 * 3.14159265358979 / 180.0;
    im::Body a = car_at(0, 0, yaw, 15000);
    im::Contact c;
    c.nx = 1;
    c.cx = 250 * std::cos(yaw) + 500 * std::sin(yaw);
    c.cz = 250 * std::sin(yaw) - 500 * std::cos(yaw);
    wall.x = c.cx;
    wall.z = c.cz;
    const double v0 = std::sqrt(a.vx * a.vx + a.vz * a.vz);
    CHECK(im::resolve(a, wall, c, im::kWallRestitution, im::kWallFriction) > 0.0);
    CHECK(std::sqrt(a.vx * a.vx + a.vz * a.vz) > v0 * 0.97);
    CHECK(a.w < 0.0);  // the nose is turned away from the wall, along it
    // straight on: no speed left into the wall
    im::Body b = car_at(0, 0, 0, 15000);
    im::Contact d;
    d.nz = -1;
    d.cz = -500;
    wall.x = 0;
    wall.z = -500;
    im::resolve(b, wall, d, im::kWallRestitution, im::kWallFriction);
    CHECK(b.vz > 0.0);  // bounced back
    CHECK(b.vz < 15000.0 * 0.25);
}

TEST_CASE("impacts: a car's outline is the hull of its lower body, without the spoiler") {
    scr::Model m;
    scr::Part body;
    body.name = "fauto";
    // a body 600 wide and 1000 long from y -400 (roof) to 0 (sill); the wheels at y 0
    for (int x : {-300, 300})
        for (int z : {-500, 500})
            for (int y : {-400, -100, 0}) body.vertices.push_back({int16_t(x), int16_t(y), int16_t(z)});
    body.vertices.push_back({0, -50, -560});  // a bumper's nose
    scr::Part spoiler;
    spoiler.name = "rauto";
    for (int x : {-400, 400}) spoiler.vertices.push_back({int16_t(x), -390, 600});  // high and wide: left out
    spoiler.vertices.push_back({0, 0, 0});
    m.parts = {body, spoiler};
    const auto o = im::body_outline(m, 0);
    REQUIRE(o.size() == 5);
    double front, rear, half_w;
    im::outline_extents(o, front, rear, half_w);
    CHECK(front == -560);
    CHECK(rear == 500);
    CHECK(half_w == 300);
    // two such cars side by side touch along their sides
    im::Body a = car_at(0, 0, 0, 0), b = car_at(590, 0, 0, 0);
    a.outline = b.outline = &o;
    im::Contact c;
    REQUIRE(im::find_contact(a, b, c));
    CHECK(std::fabs(c.depth - 10.0) < 1e-6);
    CHECK(c.nx > 0.99);
    b.x = 610;
    CHECK(!im::find_contact(a, b, c));
}

TEST_CASE("impacts: a car's outline leaves out its headlights' light on the road (MAP4)") {
    scr::Model m;
    scr::Part body;
    body.name = "fauto";
    for (int x : {-300, 300})
        for (int z : {-700, 700})
            for (int y : {0, 100, 300}) body.vertices.push_back({int16_t(x), int16_t(y), int16_t(z)});
    m.parts = {body};
    for (int x : {-220, 220})
        for (int z : {-450, 450}) {
            scr::Part w;
            w.name = "wheel";
            w.wheel = true;
            w.offset = {x, 100, z};
            m.parts.push_back(w);
        }
    const auto plain = im::body_outline(m, 100);
    REQUIRE(plain.size() == 4);
    // the beam: from just ahead of the bumper, widening, along the ground
    scr::Part& lit = m.parts[0];
    for (int x : {-450, 450}) lit.vertices.push_back({int16_t(x), -17, -950});
    for (int x : {-1594, 1596}) lit.vertices.push_back({int16_t(x), -17, -4044});
    CHECK(im::body_outline(m, 100) == plain);
}

TEST_CASE("impacts: a wheel swung past the road's edge takes the road's height beside it") {
    // a made-up road, 4000 wide, that falls by a quarter towards -z
    scr::Track track;
    scr::Part road;
    road.name = "ROAD";
    for (const auto& [x, z] : {std::pair{2000, -4000}, {-2000, -4000}, {-2000, 4000}, {2000, 4000}})
        road.vertices.push_back({int16_t(x), int16_t(z / 4), int16_t(z)});
    scr::Face quad;
    quad.count = 4;
    quad.vtx = {0, 1, 2, 3};
    quad.normal = {0, 16384, -4096};
    road.faces.push_back(quad);
    road.collision_faces = {0};
    road.bound_r = 4600;
    scr::Model object;
    object.parts.push_back(road);
    track.objects.push_back(object);
    track.placements.emplace_back();
    track.cells[128 * 256 + 128] = {0};

    scr::CarSetup setup;
    setup.maxspd = 20000;
    setup.maxrpm = 9000;
    setup.grip = 1;
    setup.sh_rap = {1, 1, 1, 1, 1, 1};
    setup.wheel_pos = {{{-250, -400}, {-250, 400}, {250, -400}, {250, 400}}};

    // drifting by the edge, 3000 further down the road than its wheels last knew: the largest
    // distance of a wheel from the road's slope
    auto worst = [&](bool weighty, int x, float drift) {
        scr::Car car;
        car.reset(setup, track, 0, 2500);
        car.weighty = weighty;
        car.pos_x = x;
        car.pos_z = -500;
        car.drift_angle = drift;
        car.update(track, scr::CarInput{}, 0.02f, 49);
        CHECK(!car.wall_contact);
        int off = 0, most = 0;
        for (const auto& w : car.wheel) {
            off += !scr::ground_query(track, w.x, w.z).has_value();
            most = std::max(most, std::abs(w.ground_y - w.z / 4));
        }
        CHECK(off > 0);
        return most;
    };
    for (const int side : {-1, 1})
        for (const float drift : {-0.9f, 0.9f}) {
            CHECK(worst(true, side * 1700, drift) < 120);
            CHECK(worst(false, side * 1700, drift) > 500);  // the original's: the height it had
        }
}

TEST_CASE("impacts: a car steered into a bend of the road's edge gets away from it") {
    auto dir = scr::find_game_dir();
    if (!dir) SKIP("original game data not present");
    auto map = scr::resolve_game_file(*dir, "GFX/MAP2H.DAT");
    auto gen = scr::resolve_game_file(*dir, "DATA/GEN.DAT");
    REQUIRE(map.has_value());
    REQUIRE(gen.has_value());
    auto track = scr::load_track(*map, "MAP2");
    auto model = scr::load_object(*map, "AUTO00.3DX");
    auto a = scr::Archive::open(*gen);
    auto text = a ? a->read("CARS.DTR") : std::nullopt;
    REQUIRE(track.has_value());
    REQUIRE(model.has_value());
    REQUIRE(text.has_value());
    auto cars = scr::DtrFile(std::string(text->begin(), text->end())).pack_section("CARS_DATA", 0x40, 0x40);
    REQUIRE(cars.has_value());
    const scr::CarSetup setup = scr::car_setup(cars->data(), *model);
    // places where it stayed for good: held along a curved edge (steering into it), and nose-on
    // where the track's way leads into the edge (hands off)
    struct Case { size_t point; float turn, speed; int gear; bool steer; };
    for (const Case& c : {Case{200, 0.8f, 9000.0f, 2, true}, Case{200, 1.3f, 9000.0f, 2, true}, Case{12, -0.15f, 2000.0f, 1, false}, Case{12, -0.15f, 9000.0f, 2, false}}) {
        REQUIRE(c.point < track->points.size());
        const scr::TrackPoint& p = track->points[c.point];
        scr::Car car;
        car.reset(setup, *track, p.x, p.z);
        car.weighty = true;
        car.yaw = p.heading + c.turn;
        car.speed = c.speed;
        car.gear = c.gear;
        scr::CarInput in;
        in.accel = 1023;
        if (c.steer) in.steer_right = 1023;
        scr::SimClock clock;
        int x = 0, z = 0;
        for (int i = 0; i < 500; ++i) {
            if (i == 300) x = car.pos_x, z = car.pos_z;
            clock.add_ticks(2);
            clock.begin_frame();
            car.update(*track, in, clock.frame_time(), clock.pow_table_row());
            car.camera_update();
        }
        CHECK(std::hypot(double(car.pos_x - x), double(car.pos_z - z)) > 4000.0);  // (in 4 s; it was under 1200)
    }
}

TEST_CASE("race: WEIGHTY collisions on MAP1 stay on the road and repeat exactly") {
    auto dir = scr::find_game_dir();
    if (!dir) SKIP("original game data not present");
    auto map = scr::resolve_game_file(*dir, "GFX/MAP1H.DAT");
    auto data = scr::resolve_game_file(*dir, "DATA/MAP1.DAT");
    auto gen = scr::resolve_game_file(*dir, "DATA/GEN.DAT");
    REQUIRE(map.has_value());
    REQUIRE(data.has_value());
    REQUIRE(gen.has_value());
    auto track = scr::load_track(*map, "MAP1");
    auto model = scr::load_object(*map, "AUTO00.3DX");
    auto a = scr::Archive::open(*gen);
    auto text = a ? a->read("CARS.DTR") : std::nullopt;
    REQUIRE(track.has_value());
    REQUIRE(model.has_value());
    REQUIRE(text.has_value());
    auto cars = scr::DtrFile(std::string(text->begin(), text->end())).pack_section("CARS_DATA", 0x40, 0x40);
    REQUIRE(cars.has_value());
    const scr::CarSetup setup = scr::car_setup(cars->data(), *model);
    // the player starts last on the grid and drives straight into the pack
    auto race_run = [&](bool weighty, int& hits) {
        scr::Race race;
        race.load(*data, "MAP1");
        race.weighty = weighty;
        race.start(*track, setup, std::vector<scr::CarSetup>(9, setup));
        scr::SimClock clock;
        scr::CarInput in;
        in.accel = 1023;
        hits = 0;
        for (int i = 0; i < 900; ++i) {
            clock.add_ticks(2);
            clock.begin_frame();
            race.update(*track, in, clock.frame_time(), clock.pow_table_row());
            hits += race.cpu_hit_sound;
        }
        return race;
    };
    int hits = 0, hits2 = 0;
    const scr::Race r1 = race_run(true, hits), r2 = race_run(true, hits2);
    CHECK(r1.player.weighty);
    CHECK(hits > 0);  // (it reaches the CPU cars at about frame 500)
    CHECK(hits == hits2);
    CHECK(r1.player.pos_x == r2.player.pos_x);
    CHECK(r1.player.pos_z == r2.player.pos_z);
    CHECK(r1.player.speed == r2.player.speed);
    for (size_t i = 0; i < r1.opponents.size(); ++i) {
        CHECK(r1.opponents[i].pos_x == r2.opponents[i].pos_x);
        CHECK(r1.opponents[i].pos_z == r2.opponents[i].pos_z);
        CHECK(scr::ground_query(*track, r1.opponents[i].pos_x, r1.opponents[i].pos_z).has_value());
    }
    CHECK(scr::ground_query(*track, r1.player.pos_x, r1.player.pos_z).has_value());
    // off: nothing of it runs
    const scr::Race r0 = race_run(false, hits);
    CHECK(!r0.player.weighty);
    CHECK(r0.player.shove_x == 0.0f);
    CHECK(r0.player.shove_z == 0.0f);
    for (const auto& o : r0.opponents) CHECK(o.hit_yaw == 0.0f);
}
