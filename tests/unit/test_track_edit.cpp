#include "testing.h"

#include "core/gamedata.h"
#include "core/model3d.h"
#include "core/render3d.h"
#include "core/track.h"
#include "core/track_edit.h"

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>

// The edit mode's corner moves (core/track_edit.h) on a made-up track: two square road
// pieces end to end, the second 150 units to the side, too far for the automatic welding.

namespace {

scr::Track two_pieces(int side = 150) {
    scr::Track t;
    scr::Model m;
    scr::Part part;
    part.vertices = {{0, 0, 0}, {1000, 0, 0}, {1000, 0, 1000}, {0, 0, 1000}};
    scr::Face f;
    f.count = 4;
    f.vtx = {0, 1, 2, 3, 0, 0};
    part.faces = {f};
    m.parts.push_back(part);
    scr::compute_bounds(m);
    t.objects.push_back(m);
    scr::Placement a, b;
    a.slot = b.slot = 0;
    b.x = side;
    b.z = 1000;
    t.placements = {a, b};
    scr::weld_road_joints(t);
    return t;
}

float distance(const std::array<float, 3>& a, const std::array<float, 3>& b) {
    return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
}

// the corner of placement p at object spot x, z
int corner(const scr::TrackEditor& e, int p, int x, int z) {
    for (size_t i = 0; i < e.corners().size(); ++i)
        if (e.corners()[i].placement == p && e.corners()[i].spot == std::array<int, 3>{x, 0, z}) return int(i);
    return -1;
}

} // namespace

TEST_CASE("track edits: the file reads back as written and refuses another track's") {
    scr::TrackEdits e;
    e.track = "MAP1H";
    e.placements = 1164;
    e.corners[{12, {-1024, 5, 2048}}] = {1.5f, -2.0f, 0.25f};
    e.corners[{3, {0, 0, 0}}] = {10.0f, 0.0f, 0.0f};
    scr::TrackEdits back;
    back.track = "MAP1H";
    back.placements = 1164;
    std::string err;
    REQUIRE(back.parse(e.serialize(), &err));
    CHECK(back.corners == e.corners);

    scr::TrackEdits other;
    other.track = "MAP2H";
    other.placements = 1164;
    CHECK(!other.parse(e.serialize(), &err));
    scr::TrackEdits fewer;
    fewer.track = "MAP1H";
    fewer.placements = 100;
    CHECK(!fewer.parse(e.serialize(), &err));
    scr::TrackEdits junk;
    CHECK(!junk.parse("corner 1 2 3\n", &err));
    CHECK(junk.parse("# nothing but a comment\n\n", &err));

    const auto dir = std::filesystem::temp_directory_path() / "screamer_track_edit_test";
    const std::string path = (dir / "TRACKS" / "MAP1H.TXT").string();
    REQUIRE(e.save(path));
    scr::TrackEdits loaded;
    REQUIRE(loaded.load(path, &err));
    CHECK(loaded.corners == e.corners);
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

TEST_CASE("track edits: two corners meet half way, or the second goes onto the first") {
    scr::Track t = two_pieces();
    // 150 units apart: the welding leaves them
    REQUIRE(t.welds.size() == 2);
    CHECK(t.welds[0].empty());
    CHECK(t.welds[1].empty());
    const auto base = t.welds;
    scr::TrackEditor e(t, base, {});
    const int a = corner(e, 0, 0, 1000), b = corner(e, 1, 0, 0);
    REQUIRE(a >= 0);
    REQUIRE(b >= 0);
    CHECK(distance(e.position(a), e.position(b)) == 150.0f);
    // the open joints: both ends of the pieces' meeting edges
    CHECK(e.gaps().size() == 2);

    e.select({a}, false);
    e.select({b}, true);
    REQUIRE(e.meet());
    CHECK(distance(e.position(a), e.position(b)) < 1e-3f);
    CHECK(std::fabs(e.position(a)[0] - 75.0f) < 1e-3f);
    CHECK(e.gaps().size() == 1);
    CHECK(e.dirty());
    // the renderer's shifts: one vertex of each piece, 75 units across
    REQUIRE(t.welds[0].size() == 1);
    REQUIRE(t.welds[1].size() == 1);
    CHECK(t.welds[0][0].vertex == 3);
    CHECK(std::fabs(t.welds[0][0].dx - 75.0f) < 1e-3f);
    CHECK(std::fabs(t.welds[1][0].dx + 75.0f) < 1e-3f);

    REQUIRE(e.undo());
    CHECK(distance(e.position(a), e.position(b)) == 150.0f);
    CHECK(t.welds[0].empty());
    REQUIRE(e.redo());
    CHECK(distance(e.position(a), e.position(b)) < 1e-3f);
    REQUIRE(e.undo());

    REQUIRE(e.join());  // b onto a
    CHECK(distance(e.position(a), e.position(b)) < 1e-3f);
    CHECK(e.position(a)[0] == 0.0f);
    CHECK(t.welds[0].empty());

    // nudging and putting back
    e.select({a}, false);
    REQUIRE(e.nudge(0.0f, 4.0f, 0.0f));
    CHECK(std::fabs(e.position(a)[1] - 4.0f) < 1e-3f);
    REQUIRE(e.reset_selected());
    CHECK(e.position(a) == e.corners()[size_t(a)].file);
}

TEST_CASE("track edits: the corners in a ball are put together") {
    scr::Track t = two_pieces();
    const auto base = t.welds;
    scr::TrackEditor e(t, base, {});
    const int a = corner(e, 0, 0, 1000), b = corner(e, 1, 0, 0);
    REQUIRE(a >= 0);
    REQUIRE(b >= 0);
    const auto pa = e.position(a), pb = e.position(b);
    const std::array<float, 3> middle{(pa[0] + pb[0]) / 2, (pa[1] + pb[1]) / 2, (pa[2] + pb[2]) / 2};
    CHECK(e.corners_in(middle, 70.0f).empty());  // (they are 150 apart)
    CHECK(!e.meet_in(middle, 70.0f));
    CHECK(e.corners_in(middle, 80.0f).size() == 2);
    REQUIRE(e.meet_in(middle, 80.0f));
    CHECK(distance(e.position(a), middle) < 1e-2f);
    CHECK(distance(e.position(b), middle) < 1e-2f);
    CHECK(e.selection().size() == 2);
    CHECK(!e.meet_in(middle, 80.0f));  // (already together)
    REQUIRE(e.undo());
    CHECK(distance(e.position(a), e.position(b)) == 150.0f);

    // the ball's place is under the mouse
    scr::Camera cam;
    cam.x = 300;
    cam.y = 500;
    cam.z = -700;
    cam.yaw = 333;
    cam.pitch = 1900;
    cam.roll = 40;
    const scr::Framebuffer fb(640, 400);
    float reach = 1500.0f, sx = 0, sy = 0, iz = 0;
    const auto at = e.ball_at(cam, fb, nullptr, 123.0f, 321.0f, -1, reach);
    REQUIRE(scr::project_point(cam, fb, at[0], at[1], at[2], sx, sy, iz));
    CHECK(std::fabs(sx - 123.0f) < 0.1f);
    CHECK(std::fabs(sy - 321.0f) < 0.1f);
    CHECK(std::fabs(1.0f / iz - 1500.0f) < 1.0f);
    CHECK(e.ball_at(cam, fb, nullptr, 0.0f, 0.0f, a, reach) == e.position(a));
}

TEST_CASE("track edits: two edges are snapped end to end") {
    scr::Track t = two_pieces();
    scr::TrackEditor e(t, t.welds, {});
    const int a0 = corner(e, 0, 0, 1000), a1 = corner(e, 0, 1000, 1000);
    const int b0 = corner(e, 1, 0, 0), b1 = corner(e, 1, 1000, 0);
    // picked the other way round: each end still goes to the nearer end
    e.select({a0, a1}, false);
    e.select({b1, b0}, true);
    REQUIRE(e.meet());
    CHECK(distance(e.position(a0), e.position(b0)) < 1e-3f);
    CHECK(distance(e.position(a1), e.position(b1)) < 1e-3f);
    CHECK(e.gaps().empty());
    // picking an item again takes it out
    e.select({b0, b1}, true);
    CHECK(e.selection().size() == 1);
}

TEST_CASE("track edits: edits saved for a track are applied when it loads, over its welds") {
    scr::Track t = two_pieces(10);  // close enough for the welding
    REQUIRE(!t.welds[0].empty());
    const auto base = t.welds;
    scr::TrackEdits edits;
    edits.corners[{0, {0, 0, 1000}}] = {0.0f, 7.0f, 0.0f};
    edits.corners[{5, {0, 0, 0}}] = {1.0f, 1.0f, 1.0f};  // no such placement: left out
    scr::apply_track_edits(t, base, edits);
    int edited = 0;
    for (const scr::VertexShift& s : t.welds[0])
        if (s.vertex == 3) {
            ++edited;
            CHECK(s.dx == 0.0f);
            CHECK(s.dy == 7.0f);
        }
    CHECK(edited == 1);
    CHECK(t.welds[0].size() == base[0].size());  // the other welded corner stays welded
    CHECK(t.welds[1].size() == base[1].size());
    // the editor reads the same back
    scr::TrackEditor e(t, base, edits);
    CHECK(e.edits().corners.size() == 1);
    CHECK(std::fabs(e.position(corner(e, 0, 0, 1000))[1] - 7.0f) < 1e-3f);
}

TEST_CASE("track edits: corners are picked where the renderer draws them") {
    scr::Track t = two_pieces();
    scr::TrackEditor e(t, t.welds, {});
    scr::Framebuffer fb(320, 200);
    scr::Camera cam;  // looking down -z from above the first piece's far corner
    cam.x = 0;
    cam.y = 300;
    cam.z = 3000;
    float sx, sy, iz;
    const int a = corner(e, 0, 0, 1000);
    const auto p = e.position(a);
    REQUIRE(scr::project_point(cam, fb, p[0], p[1], p[2], sx, sy, iz));
    CHECK(std::fabs(sx - 160.0f) < 0.01f);  // straight ahead, below the centre
    CHECK(sy > cam.center_y);
    // (the far corner of the piece is drawn a few pixels above it: the two marks fanned out round them)
    const auto marks = e.marks(cam, fb, nullptr, sx, sy);
    float mx = -1, my = -1;
    int fanned = 0;
    for (const auto& k : marks) {
        if (k.corner == a) mx = k.x, my = k.y;
        fanned += k.fanned >= 0;
    }
    CHECK(fanned == 2);
    CHECK(std::hypot(mx - sx, my - sy) > 5.0f);
    CHECK(e.pick_corner(cam, fb, nullptr, mx + 1.0f, my - 1.0f, 8.0f) == a);
    CHECK(e.pick_corner(cam, fb, nullptr, sx + 40.0f, sy, 8.0f) != a);
    // behind the eye: not on screen
    CHECK(!scr::project_point(cam, fb, 0.0f, 300.0f, 3100.0f, sx, sy, iz));
}

TEST_CASE("track edits: the road locked") {
    scr::Track t = two_pieces();
    t.objects[0].parts[0].faces[0].normal = {0, -16384, 0};  // (into the object: facing up, road)
    scr::TrackEditor e(t, t.welds, {});
    scr::Framebuffer fb(320, 200);
    scr::Camera cam;
    cam.x = 0;
    cam.y = 300;
    cam.z = 3000;
    const int a = corner(e, 0, 0, 1000);
    REQUIRE(a >= 0);
    CHECK(e.corners()[size_t(a)].road);
    CHECK(e.road_piece(0));
    float sx, sy, iz;
    const auto p = e.position(a);
    REQUIRE(scr::project_point(cam, fb, p[0], p[1], p[2], sx, sy, iz));
    CHECK(e.pick_corner(cam, fb, nullptr, sx, sy, 30.0f) >= 0);
    e.select({a}, false);
    e.set_road_locked(true);
    CHECK(e.selection().empty());
    CHECK(e.pick_corner(cam, fb, nullptr, sx, sy, 30.0f) < 0);
    CHECK(e.pick_face(cam, fb, sx, sy - 10.0f).placement < 0);
    e.set_road_locked(false);
    CHECK(e.pick_corner(cam, fb, nullptr, sx, sy, 30.0f) >= 0);
}

TEST_CASE("track edits: faces cut up, new corners moved, and the neighbours following") {
    // one piece of two squares side by side, used twice
    scr::Track t;
    scr::Model m;
    scr::Part part;
    part.vertices = {{0, 0, 0}, {1000, 0, 0}, {1000, 0, 1000}, {0, 0, 1000}, {2000, 0, 0}, {2000, 0, 1000}};
    part.uvs = {{0, 0}, {100, 0}, {100, 100}, {0, 100}, {200, 0}, {200, 100}};
    scr::Face f;
    f.count = 4;
    f.vtx = {0, 1, 2, 3, 0, 0};
    f.normal = {0, -16384, 0};
    scr::Face g = f;
    g.vtx = {1, 4, 5, 2, 0, 0};
    part.faces = {f, g};
    m.parts.push_back(part);
    scr::compute_bounds(m);
    t.objects.push_back(m);
    scr::Placement a, b;
    b.z = 5000;
    t.placements = {a, b};
    t.welds.assign(2, {});
    const auto base = t.welds;
    {
        scr::TrackEditor e(t, base, {});
        e.select_face({0, 0, 0}, false);
        CHECK(!e.split_faces());  // only the pure edits cut faces up
    }
    scr::TrackEditor e(t, base, {}, true);
    e.select_face({0, 0, 0}, false);
    REQUIRE(e.selection().size() == 1);
    CHECK(e.selection()[0].size() == 4);
    REQUIRE(e.split_faces());
    CHECK(e.selected_faces().size() == 4);
    REQUIRE(t.depth_object.size() == 2);
    CHECK(t.depth_object[0] == 0);
    CHECK(t.depth_object[1] == -1);  // the other placement keeps the object
    const scr::Part& p = scr::drawn_model(t, 0).parts[0];
    CHECK(p.faces.size() == 5);
    CHECK(p.faces[1].count == 5);  // the neighbour has the new corner of their edge
    CHECK(t.objects[0].parts[0].faces.size() == 2);  // the game's own is as it was
    // both faces' vertices at that corner move together
    const int mid = corner(e, 0, 1000, 500);
    REQUIRE(mid >= 0);
    CHECK(e.corners()[size_t(mid)].vertices.size() == 2);
    e.select({mid}, false);
    REQUIRE(e.nudge(0, -50, 0));
    CHECK(t.welds[0].size() == 2);
    CHECK(scr::drawn_model(t, 0).parts[0].faces[1].folded);
    // a split of a moved edge starts on it
    e.select_face({0, 0, 1}, false);
    CHECK(e.selection()[0].size() == 5);
    REQUIRE(e.split_faces());
    REQUIRE(corner(e, 0, 1000, 500) >= 0);
    CHECK(e.position(corner(e, 0, 1000, 500))[1] == -50.0f);
    // dragging is one step
    const int c = corner(e, 0, 500, 500);
    REQUIRE(c >= 0);
    e.select({c}, false);
    e.begin_drag();
    e.drag(0, 10, 0);
    e.drag(0, 20, 0);
    e.end_drag();
    CHECK(e.position(corner(e, 0, 500, 500))[1] == 20.0f);
    // the file reads back the same
    scr::TrackEdits back;
    REQUIRE(back.parse([&] {
        scr::TrackEdits w = e.edits();
        w.track = "X";
        return w.serialize();
    }()));
    CHECK(back.ops == e.edits().ops);
    CHECK(back.corners == e.edits().corners);
    REQUIRE(e.undo());
    CHECK(e.position(corner(e, 0, 500, 500))[1] == 0.0f);
    REQUIRE(e.undo());
    REQUIRE(e.undo());
    REQUIRE(e.undo());
    CHECK(t.depth_objects.empty());
    REQUIRE(e.redo());
    CHECK(scr::drawn_model(t, 0).parts[0].faces.size() == 5);
    // copied, with its edits; the copy is only drawn
    e.select_face({0, 0, 0}, false);
    REQUIRE(e.copy_pieces(300, 0, 0));
    REQUIRE(t.placements.size() == 3);
    CHECK(t.own_placements == 2);
    CHECK(t.placements[2].x == 300);
    CHECK(t.placements[2].slot == 1);
    CHECK(t.welds.size() == 3);
    CHECK(scr::drawn_model(t, 2).parts[0].faces.size() == 5);
    CHECK(e.selection().size() == 1);
    CHECK(e.selected_faces().size() == 5);
    REQUIRE(e.nudge(0, 7, 0));
    CHECK(e.position(corner(e, 2, 0, 0))[1] == 7.0f);
    CHECK(e.position(corner(e, 2, 0, 0))[0] == 300.0f);
    CHECK(e.position(corner(e, 0, 0, 0))[1] == 0.0f);
    {
        scr::TrackEdits w = e.edits(), r;
        w.track = "X";
        REQUIRE(r.parse(w.serialize()));
        CHECK(r.ops == w.ops);
        CHECK(r.corners == w.corners);
        CHECK(w.placements == 2);
        scr::Track u = t;
        u.placements.resize(2);
        u.own_placements = 0;
        scr::apply_track_edits(u, base, r, true);
        CHECK(u.placements.size() == 3);
        scr::apply_track_edits(u, base, {});
        CHECK(u.placements.size() == 2);
    }
    REQUIRE(e.undo());
    REQUIRE(e.undo());
    CHECK(t.placements.size() == 2);
    // a texture that tiles: dragging the far edge out goes on with it, moving it all does not
    {
        bool tiles = false;
        e.select_face({1, 0, 0}, false);
        REQUIRE(e.toggle_tiling(tiles));
        CHECK(tiles);
        e.select({corner(e, 1, 2000, 0)}, false);
        e.select({corner(e, 1, 2000, 1000)}, true);
        REQUIRE(e.nudge(3000, 40, 0));
        const scr::Part& q = scr::drawn_model(t, 1).parts[0];
        CHECK(q.uvs[4][0] == 500);  // 0.1 a unit, 2000 + 3000 units out
        CHECK(q.uvs[4][1] == 0);
        CHECK(q.uvs[0][0] == 0);
        REQUIRE(e.undo());
        e.select_face({1, 0, 0}, false);
        e.select_piece();
        REQUIRE(e.nudge(700, 0, 0));
        CHECK(scr::drawn_model(t, 1).parts[0].uvs[4][0] == 200);
        REQUIRE(e.undo());
        REQUIRE(e.undo());
    }
    // turned: a quarter about the middle and back; the texture turns along
    {
        e.select_face({1, 0, 0}, false);
        bool tiles = false;
        REQUIRE(e.toggle_tiling(tiles));
        e.select_piece();
        REQUIRE(e.rotate({0, 1, 0}, 45.0f));
        REQUIRE(e.rotate({0, 2, 0}, 45.0f));
        const auto p0 = e.position(corner(e, 1, 0, 0));  // (middle: 1000, 0, 5500)
        CHECK((distance(p0, {500.0f, 0.0f, 6500.0f}) < 1.0f));
        CHECK(e.edits().ops.back().kind == scr::MeshOp::Turn);
        CHECK((distance(e.axis(0, false), {1, 0, 0}) < 1e-3f));
        CHECK((distance(e.axis(0, true), {0, 0, -1}) < 1e-3f));  // (its own, turned with it)
        CHECK((e.edits().ops.back().at == std::array<int, 3>{0, 90000, 0}));
        for (size_t v = 0; v < 6; ++v) {
            CHECK(std::abs(scr::drawn_model(t, 1).parts[0].uvs[v][0] - part.uvs[v][0]) <= 1);
            CHECK(std::abs(scr::drawn_model(t, 1).parts[0].uvs[v][1] - part.uvs[v][1]) <= 1);
        }
        REQUIRE(e.undo());
        REQUIRE(e.undo());
        REQUIRE(e.undo());
    }
    // scaled about the middle: one way, or every way
    {
        e.select_face({1, 0, 0}, false);
        e.select_piece();
        const std::array<float, 3> x{1, 0, 0};
        REQUIRE(e.scale(&x, 2.0f));
        CHECK((distance(e.position(corner(e, 1, 0, 0)), {-1000.0f, 0.0f, 5000.0f}) < 1.0f));
        REQUIRE(e.undo());
        REQUIRE(e.scale(nullptr, 0.5f));
        CHECK((distance(e.position(corner(e, 1, 0, 0)), {500.0f, 0.0f, 5250.0f}) < 1.0f));
        REQUIRE(e.undo());
    }
    // hidden
    e.select_face({0, 0, 2}, false);
    REQUIRE(e.hide_faces());
    CHECK(scr::drawn_model(t, 0).parts[0].faces[2].count == 0);
}
TEST_CASE("track edits: a flat over picked corners, its texture and tiles, kept in the file") {
    scr::Track t = two_pieces(2000);
    t.welds.assign(2, {});
    const auto base = t.welds;
    scr::TrackEdits named;
    named.track = "TEST";
    scr::TrackEditor e(t, base, named, true);
    // three corners of the first piece and one of the second: a flat between them
    const int c0 = corner(e, 0, 0, 0), c1 = corner(e, 0, 1000, 0), c2 = corner(e, 1, 1000, 1000), c3 = corner(e, 1, 0, 1000);
    REQUIRE(c0 >= 0);
    REQUIRE(c3 >= 0);
    std::string why;
    e.select({c0}, false);
    e.select({c1}, true);
    CHECK(!e.make_flat(&why));  // two are not enough
    e.select({c3}, true);  // (out of order round it: the outline is the same)
    e.select({c2}, true);
    REQUIRE(e.make_flat(&why));
    REQUIRE(t.placements.size() == 3);
    const scr::Model& m = scr::drawn_model(t, 2);
    REQUIRE(m.parts.size() == 1);
    CHECK(m.parts[0].vertices.size() == 4);
    CHECK(m.parts[0].faces.size() == 2);  // one face a side
    CHECK(m.parts[0].faces[0].count == 4);
    CHECK(m.parts[0].faces[0].normal[1] == -m.parts[0].faces[1].normal[1]);
    REQUIRE(e.picked_flats().size() == 1);
    // the texture three times across, twice along: the corners' texture spots that far apart
    REQUIRE(e.flat_tiles(2, 1));
    const auto& uvs = scr::drawn_model(t, 2).parts[0].uvs;
    int top_u = 0, top_v = 0;
    for (const auto& uv : uvs) top_u = std::max<int>(top_u, uv[0]), top_v = std::max<int>(top_v, uv[1]);
    CHECK(top_u == 768);
    CHECK(top_v == 512);
    CHECK(e.flat_turn());
    REQUIRE(e.undo());
    // written and read back
    scr::TrackEdits back;
    REQUIRE(back.parse(e.edits().serialize()));
    REQUIRE(back.ops.size() == 1);
    CHECK(back.ops[0] == e.edits().ops[0]);
    CHECK((back.ops[0].tiles == std::array<int, 2>{3, 2}));
    // an L of six corners: cut into triangles, both sides
    scr::MeshOp l;
    l.kind = scr::MeshOp::Flat;
    l.points = {{0, 0, 0}, {2000, 0, 0}, {2000, 0, 1000}, {1000, 0, 1000}, {1000, 0, 2000}, {0, 0, 2000}};
    scr::Placement lp;
    scr::Model lm;
    REQUIRE(scr::make_flat(t, l, lp, lm));
    CHECK(lm.parts[0].faces.size() == 8);  // four triangles a side
    for (const scr::Face& f : lm.parts[0].faces) CHECK(f.count == 3);
    // in a line: nothing
    l.points = {{0, 0, 0}, {1000, 0, 0}, {2000, 0, 0}};
    CHECK(!scr::make_flat(t, l, lp, lm));
}

TEST_CASE("track edits: corners lined up between the first and the last picked") {
    scr::Track t = two_pieces();
    t.welds.assign(2, {});
    scr::TrackEditor e(t, t.welds, {});
    const int a = corner(e, 0, 0, 0), m = corner(e, 0, 1000, 0), b = corner(e, 0, 1000, 1000);
    REQUIRE(m >= 0);
    e.select({a}, false);
    e.select({m}, true);
    CHECK(!e.line_up());  // two: no line to put anything on
    e.select({b}, true);
    REQUIRE(e.line_up());
    // (1000, 0) onto the line from (0, 0) to (1000, 1000): its nearest point, half way
    const auto p = e.position(m);
    CHECK(std::fabs(p[0] - 500.0f) < 1.0f);
    CHECK(std::fabs(p[2] - 500.0f) < 1.0f);
    CHECK(e.position(a) == e.corners()[size_t(a)].file);  // the ends stay
}

TEST_CASE("track edits: a drag locked to an axis keeps up with the mouse") {
    scr::Camera cam;
    cam.x = 300, cam.y = 500, cam.z = -200, cam.yaw = 130, cam.pitch = 40;
    const scr::Mat3 vm = scr::view_matrix(cam);
    const std::array<float, 3> cam_at{cam.x, cam.y, cam.z};
    const auto row = [&](int i, const std::array<float, 3>& p) {
        return vm.m[i][0] * (p[0] - cam_at[0]) + vm.m[i][1] * (p[1] - cam_at[1]) + vm.m[i][2] * (p[2] - cam_at[2]);
    };
    // a point 3000 ahead and a little to the side
    std::array<float, 3> from{};
    for (size_t k = 0; k < 3; ++k) from[k] = cam_at[k] - 3000.0f * vm.m[2][k] + 400.0f * vm.m[0][k];
    for (const std::array<float, 3> axis : {std::array<float, 3>{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {0.6f, 0, 0.8f}})
        for (const float t : {-700.0f, 250.0f, 900.0f}) {
            const std::array<float, 3> to{from[0] + axis[0] * t, from[1] + axis[1] * t, from[2] + axis[2] * t};
            // where the mouse goes to be on it there, at the depth it began at
            const float d0 = 128.0f - row(2, from), d1 = 128.0f - row(2, to);
            const float right = row(0, to) * d0 / d1 - row(0, from), up = row(1, to) * d0 / d1 - row(1, from);
            CHECK(std::abs(scr::TrackEditor::drag_along(cam, from, axis, right, up) - t) < 1.0f);
        }
    CHECK(scr::TrackEditor::drag_along(cam, from, {1, 0, 0}, 0, 0) == 0.0f);
}

TEST_CASE("track edits: the nudge keys along a locked axis") {
    const std::array<float, 3> ahead{0, 0, -1}, right{-1, 0, 0}, up{0, 1, 0};
    const auto way = [&](const std::array<float, 3>& axis, const std::array<float, 3>& key) { return scr::TrackEditor::nudge_way(axis, key, ahead, right); };
    CHECK(way({0, 0, 1}, ahead) == -1.0f);  // the way the key points
    CHECK(way({0, 0, 1}, {0, 0, 1}) == 1.0f);
    CHECK(way({1, 0, 0}, right) == -1.0f);
    CHECK(way({0, 1, 0}, up) == 1.0f);
    CHECK(way({0, 1, 0}, ahead) == 1.0f);  // square to it: up the screen is up
    CHECK(way({0, 1, 0}, {0, 0, 1}) == -1.0f);
    CHECK(way({0, 0, 1}, right) == -1.0f);  // and right goes as ahead does
    CHECK(way({0, 0, 1}, {0, -1, 0}) == 1.0f);
}

TEST_CASE("track edits: a piece copied next to itself along an axis, edge on edge") {
    scr::Track t = two_pieces(5000);
    const auto base = t.welds;
    {
        scr::TrackEditor e(t, base, {});
        e.select({corner(e, 0, 0, 0)}, false);
        CHECK(!e.copy_along(e.axis(0, false), 1));  // only the pure edits copy
    }
    scr::TrackEditor e(t, base, {}, true);
    e.select({corner(e, 0, 0, 0)}, false);
    CHECK(!e.copy_along(e.axis(1, false), 1));  // flat: no length up
    REQUIRE(e.copy_along(e.axis(0, false), 1));
    REQUIRE(t.placements.size() == 3);
    CHECK(t.placements[2].x == 1000);
    CHECK(t.placements[2].z == 0);
    // the copy is picked: again goes on; the other way along z
    REQUIRE(e.copy_along(e.axis(0, false), 1));
    CHECK(t.placements[3].x == 2000);
    REQUIRE(e.copy_along(e.axis(2, false), -1));
    CHECK(t.placements[4].x == 2000);
    CHECK(t.placements[4].z == -1000);
    // as far as it reaches now: a corner moved out makes it longer
    e.select({corner(e, 4, 1000, 0)}, false);
    e.begin_drag();
    e.drag(200, 0, 0);
    e.end_drag();
    REQUIRE(e.copy_along(e.axis(0, false), 1));
    CHECK(t.placements[5].x == 2000 + 1200);
}

TEST_CASE("track edits: what is picked as text") {
    scr::Track t = two_pieces();
    const auto base = t.welds;
    scr::TrackEditor e(t, base, {});
    const int a = corner(e, 0, 0, 1000);
    REQUIRE(a >= 0);
    e.select({a}, false);
    const std::string near = e.dump_selection();
    CHECK(near.find("piece 0 object") != std::string::npos);
    CHECK(near.find("piece 1 object") == std::string::npos);  // (150 units away)
    CHECK(near.find("corner " + std::to_string(a) + " piece 0 spot 0 0 1000") != std::string::npos);
    CHECK(near.find("picked 1") != std::string::npos);
    CHECK(near.find("\nface 0 ") != std::string::npos);
    const std::string wide = e.dump_selection(200.0f);
    CHECK(wide.find("piece 1 object") != std::string::npos);
}

TEST_CASE("track edits: the texture slid at picked corners or faces, kept in the file") {
    scr::Track t = two_pieces(2000);
    t.welds.assign(2, {});
    scr::TrackEdits named;
    named.track = "TEST";
    scr::TrackEditor e(t, t.welds, named, true);
    const int c = corner(e, 0, 1000, 0);
    REQUIRE(c >= 0);
    e.select({c}, false);
    REQUIRE(e.slide_texture(8, -3));  // (whole steps; the file has sixteenths)
    REQUIRE(e.slide_texture(1, 0));
    REQUIRE(e.edits().ops.size() == 1);  // (slid again: added to)
    {
        const scr::Part& part = scr::drawn_model(t, 0).parts[0];
        REQUIRE(part.uvs.size() >= 4);
        CHECK((part.uvs[1] == std::array<int16_t, 2>{9, -3}));
        CHECK((part.uvs[0] == std::array<int16_t, 2>{0, 0}));
        CHECK((part.uvs[2] == std::array<int16_t, 2>{0, 0}));
    }
    scr::TrackEdits back;
    REQUIRE(back.parse(e.edits().serialize()));
    REQUIRE(back.ops.size() == 1);
    CHECK(back.ops[0] == e.edits().ops[0]);
    REQUIRE(e.slide_texture(-9, 3));
    CHECK(e.edits().ops.empty());  // (slid back: gone)
    // a picked face: all of its corners
    e.clear_selection();
    e.select_face({0, 0, 0}, false);
    REQUIRE(e.slide_texture(0, 5));
    const scr::Part& part = scr::drawn_model(t, 0).parts[0];
    for (size_t v = 0; v < 4; ++v) CHECK(part.uvs[v][1] == 5);
    REQUIRE(e.undo());
    CHECK(e.edits().ops.empty());
}

TEST_CASE("track edits: a wall of MAP3 made flat, its texture even") {
    auto dir = scr::find_game_dir();
    if (!dir) SKIP("original game data not present");
    auto map = scr::resolve_game_file(*dir, "GFX/MAP3H.DAT");
    REQUIRE(map.has_value());
    auto track = scr::load_track(*map, "MAP3");
    REQUIRE(track.has_value());
    scr::Track& t = *track;
    const auto base = t.welds;
    scr::TrackEdits named;
    named.track = "MAP3H";
    named.placements = t.placements.size();
    scr::TrackEditor e(t, base, named, true);
    // the brick building's front (placement 918: its faces facing along the object's x)
    const int pl = 918;
    const scr::Model& m = scr::drawn_model(t, pl);
    REQUIRE(!m.parts.empty());
    std::vector<int> faces;
    for (size_t fi = 0; fi < m.parts[0].faces.size(); ++fi) {
        const scr::Face& f = m.parts[0].faces[fi];
        if (f.count >= 3 && std::abs(f.normal[0]) > 16000) faces.push_back(int(fi));
    }
    REQUIRE(faces.size() >= 10);
    for (size_t i = 0; i < faces.size(); ++i) e.select_face({pl, 0, faces[i]}, i > 0);
    std::string why;
    REQUIRE(e.even_wall(&why));
    // every corner of those faces now on one even mapping: across, a straight line of the position
    const scr::Model& after = scr::drawn_model(t, pl);
    const scr::Part& part = after.parts[0];
    double worst = 0;
    for (const int fi : faces) {
        const scr::Face& f = part.faces[size_t(fi)];
        for (size_t i = 0; i < f.count; ++i) {
            const size_t v = f.vtx[i];
            // (u against z: 126 steps over 8272 units from 127 at -4136, as the object has it)
            const double want = 127.0 + (double(part.vertices[v].z) + 4136.0) * 126.0 / 8272.0;
            if (part.vertices[v].x == -3102) worst = std::max(worst, std::fabs(scr::uv_at(part, v, 0) - want));
        }
    }
    CHECK(worst < 0.6);
    if (const char* out = std::getenv("SCR_WALL_OUT")) e.edits().save(out);
}

TEST_CASE("track edits: a wall of MAP3 made one face, its texture even") {
    auto dir = scr::find_game_dir();
    if (!dir) SKIP("original game data not present");
    auto map = scr::resolve_game_file(*dir, "GFX/MAP3H.DAT");
    REQUIRE(map.has_value());
    auto track = scr::load_track(*map, "MAP3");
    REQUIRE(track.has_value());
    scr::Track& t = *track;
    scr::TrackEdits named;
    named.track = "MAP3H";
    named.placements = t.placements.size();
    if (const char* from = std::getenv("SCR_FACE_EDITS")) REQUIRE(named.load(from));  // (to look at: over someone's edits)
    else named.corners[{918, {3102, -4448, -2068}}] = {0, -16, 0};  // (a corner along the top edge 16 units out past it)
    scr::TrackEditor e(t, t.welds, named, true);
    const int pl = std::getenv("SCR_FACE_PL") ? std::atoi(std::getenv("SCR_FACE_PL")) : 918;
    const scr::Model& m = scr::drawn_model(t, pl);
    std::vector<int> faces;
    for (size_t fi = 0; fi < m.parts[0].faces.size(); ++fi) {
        const scr::Face& f = m.parts[0].faces[fi], &f0 = m.parts[0].faces[std::getenv("SCR_FACE_REF") ? size_t(std::atoi(std::getenv("SCR_FACE_REF"))) : 0];
        const bool front = pl == 918 ? std::abs(f.normal[0]) > 16000
                                     : f.count >= 3 && f.material == f0.material &&
                                           int64_t(f.normal[0]) * f0.normal[0] + int64_t(f.normal[1]) * f0.normal[1] + int64_t(f.normal[2]) * f0.normal[2] > int64_t(16000) * 16000;
        if (const char* mat = std::getenv("SCR_FACE_MAT"))  // (to look at: the faces of that texture, facing as the first)
            if (f.count >= 3 && f.material == std::atoi(mat) * 16 && std::abs(int64_t(f.normal[0]) * f0.normal[0] + int64_t(f.normal[2]) * f0.normal[2]) > int64_t(15000) * 16384) faces.push_back(int(fi));
        if (std::getenv("SCR_FACE_MAT")) continue;
        if (f.count >= 3 && front) faces.push_back(int(fi));
    }
    if (const char* list = std::getenv("SCR_FACE_LIST")) {  // (to look at: these faces instead)
        faces.clear();
        for (const char* c = list; *c;) {
            faces.push_back(std::atoi(c));
            while (*c && *c != ',') ++c;
            if (*c) ++c;
        }
    }
    for (size_t i = 0; i < faces.size(); ++i) e.select_face({pl, 0, faces[i]}, i > 0);
    const size_t before = t.placements.size();
    std::string why;
    const bool made = e.even_wall(&why, true);
    if (!made) std::fprintf(stderr, "why: %s\n", why.c_str());
    REQUIRE(made);
    REQUIRE(t.placements.size() == before + 1);
    const scr::Part& flat = scr::drawn_model(t, before).parts[0];
    if (pl == 918) CHECK(flat.vertices.size() == 4);  // (the front's four corners: the one off the edge put on it)
    if (std::getenv("SCR_FACE_PL")) std::fprintf(stderr, "%zu faces picked; flat: %zu corners, %zu faces\n", faces.size(), flat.vertices.size(), flat.faces.size());
    CHECK(flat.fine_uvs.size() == flat.vertices.size());
    for (const int fi : faces) CHECK(scr::drawn_model(t, pl).parts[0].faces[size_t(fi)].count == 0);  // (put away)
    scr::TrackEdits back;
    REQUIRE(back.parse(e.edits().serialize()));
    CHECK(back.ops == e.edits().ops);
    if (const char* out = std::getenv("SCR_FACE_OUT")) e.edits().save(out);
    if (std::getenv("SCR_FACE_PL")) return;
    // the new face made one face again (picked from the front only): the first put away, back too
    e.select_face({int(before), 0, 0}, false);
    REQUIRE(e.even_wall(&why, true));
    for (const scr::Face& f : scr::drawn_model(t, before).parts[0].faces) CHECK(f.count == 0);
}

TEST_CASE("track edits: MAP3's kerbs closed behind (backs)") {
    auto dir = scr::find_game_dir();
    if (!dir) SKIP("original game data not present");
    auto map = scr::resolve_game_file(*dir, "GFX/MAP3H.DAT");
    REQUIRE(map.has_value());
    auto track = scr::load_track(*map, "MAP3");
    REQUIRE(track.has_value());
    scr::Track& t = *track;
    scr::TrackEdits named;
    named.track = "MAP3H";
    named.placements = t.placements.size();
    scr::TrackEditor e(t, t.welds, named, true);
    const int pl = 1146;  // (a kerb: its top, and its side along the road of texture 23)
    const auto count = [&](uint16_t material) {
        int n = 0;
        for (const scr::Face& f : scr::drawn_model(t, pl).parts[0].faces) n += f.count >= 3 && f.material == material;
        return n;
    };
    const int sides = count(23 * 16);
    REQUIRE(sides == 4);
    int face = 0;
    for (const scr::Face& f : scr::drawn_model(t, pl).parts[0].faces) {
        if (f.material == 23 * 16) break;
        ++face;
    }
    e.select_face({pl, 0, face}, false);
    std::string why;
    bool on = false;
    REQUIRE(e.toggle_backs(&why, &on));
    CHECK(on);
    CHECK(count(23 * 16) == 2 * sides);  // (a back for each)
    scr::TrackEdits back;
    REQUIRE(back.parse(e.edits().serialize()));
    CHECK(back.ops == e.edits().ops);
    e.select_face({pl, 0, face}, false);
    REQUIRE(e.toggle_backs(&why, &on));
    CHECK(!on);
    CHECK(count(23 * 16) == sides);
}

TEST_CASE("settings files: written where missing, left alone where there") {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "screamer_missing_configs";
    fs::remove_all(dir);
    const auto text = [](const fs::path& p) {
        std::ifstream in(p, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    CHECK(scr::write_missing_configs(dir.string()) == 8);
    for (const char* f : {"LIGHTS.TXT", "SSAO.TXT", "SUNS.TXT"}) CHECK(!text(dir / f).empty());
    for (const char* t : {"MAP1H", "MAP2H", "MAP3H", "MAP4H", "MAP5H"}) {
        CHECK(text(dir / "TRACKS" / (std::string(t) + "_PURE.TXT")) == scr::builtin_pure_edits(t));
        CHECK(!scr::builtin_pure_edits(t).empty());
    }
    CHECK(text(dir / "SSAO.TXT").rfind("on ", 0) == 0);
    // the player's own stays, even an empty one; a missing one comes back
    std::ofstream(dir / "SUNS.TXT") << "MAP1 0 1 0 1\n";
    std::ofstream(dir / "LIGHTS.TXT").close();
    fs::remove(dir / "TRACKS" / "MAP3H_PURE.TXT");
    const std::string mine = text(dir / "SUNS.TXT");
    CHECK(scr::write_missing_configs(dir.string()) == 1);
    CHECK(text(dir / "SUNS.TXT") == mine);
    CHECK(text(dir / "LIGHTS.TXT").empty());
    CHECK(text(dir / "TRACKS" / "MAP3H_PURE.TXT") == scr::builtin_pure_edits("MAP3H"));
    fs::remove_all(dir);
}
