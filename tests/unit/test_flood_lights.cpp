#include "testing.h"

#include "core/flood_lights.h"
#include "core/track_mesh.h"

#include <cmath>
#include <sstream>

using namespace scr;

TEST_CASE("flood lights: a line, the aim made unit, comments and bad lines left out") {
    std::istringstream in(
        "# the stands\n"
        "map4 100 200 -300 aim 0 -2 0 255 240 200 8 40 row 1   # over the start\n"
        "MAP4 1 2 3 0 0 1 10 20 30 2 60\n"
        "MAP4 1 2 3 0 0\n"
        "MAP4 1 2 3 0 0 0 1 1 1 1 1\n"
        "\n");
    int bad = 0;
    const auto ls = parse_flood_lights(in, &bad);
    CHECK(bad == 2);  // (too short; no aim)
    REQUIRE(ls.size() == 2);
    CHECK(ls[0].track == "MAP4");
    CHECK(ls[0].pos[0] == 100.0f);
    CHECK(ls[0].pos[2] == -300.0f);
    CHECK(ls[0].aim[1] == -1.0f);
    CHECK(ls[0].rgb[1] == 240.0f);
    CHECK(ls[0].strength == 8.0f);
    CHECK(ls[0].cone == 40.0f);
    CHECK(ls[0].row == 1);
    CHECK(ls[1].row == -1);
    CHECK(ls[1].aim[2] == 1.0f);
}

TEST_CASE("flood lights: a row's shorthand, and a line read back as written") {
    std::istringstream in("MAP4 0 1000 0 0 -1 0 255 255 255 4 50 row 2 to 1000 1000 0 5\n");
    const auto ls = parse_flood_lights(in);
    REQUIRE(ls.size() == 5);
    CHECK(ls[2].pos[0] == 500.0f);
    CHECK(ls[4].pos[0] == 1000.0f);
    for (const auto& l : ls) CHECK(l.row == 2);
    std::istringstream again(format_flood_light(ls[3]));
    const auto back = parse_flood_lights(again);
    REQUIRE(back.size() == 1);
    CHECK(back[0] == ls[3]);
    CHECK(flood_lights_of(ls, "MAP1").empty());
    CHECK(flood_lights_of(ls, "MAP4").size() == 5);
}

TEST_CASE("flood lights: the rig, a bar over a row and a disc a lamp, at the end of the mesh") {
    std::istringstream in("MAP4 0 1000 0 0 -1 0 255 255 255 4 50 row 1 to 1000 1000 0 3\nMAP4 5000 800 0 0 -1 0 255 200 100 4 50\n");
    const auto ls = parse_flood_lights(in);
    TrackMesh m;
    add_flood_rig(ls, m);
    CHECK(m.floods.size() == ls.size() * TrackMesh::kFloodFloats);
    CHECK(m.rig.first == 0);
    CHECK(m.rig.count == 12 + 4 * 16);  // (a box; four discs)
    CHECK(m.tri_count() == m.rig.count);
    // the bar: over the lamps, past the ends
    float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
    for (size_t t = 0; t < 12; ++t)
        for (int k = 0; k < 3; ++k)
            for (int c = 0; c < 3; ++c) {
                const float v = m.tris[t * TrackMesh::kTriTexels * 4 + size_t(k) * 4 + size_t(c)];
                lo[c] = std::min(lo[c], v), hi[c] = std::max(hi[c], v);
            }
    CHECK(lo[0] == -(kFloodBarPast + kFloodDisc * 0.5f));
    CHECK(hi[0] == 1000.0f + kFloodBarPast + kFloodDisc * 0.5f);
    CHECK(lo[1] >= 1000.0f);
    CHECK(hi[1] - lo[1] == kFloodBar);
    // a disc's triangle: glowing, facing down
    const float* d = m.tris.data() + 12 * TrackMesh::kTriTexels * 4;
    CHECK((int(d[15]) & TrackMesh::kGlow) != 0);
    CHECK(d[17] == 1.0f);  // (its normal into it: up)
    CHECK(d[1] == 1000.0f);
}
