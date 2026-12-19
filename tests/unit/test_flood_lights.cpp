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

TEST_CASE("flood lights: the rig drawn with a picture, one for each lamp, both sides") {
    std::istringstream in("MAP4 0 1000 0 1 0 0 255 255 255 4 50 row 1 size 360 to 0 1000 1000 2\nMAP4 5000 800 0 0 0 1 255 200 100 4 50\n");
    const auto ls = parse_flood_lights(in);
    REQUIRE(ls.size() == 3);
    TrackMesh m;
    add_flood_rig(ls, m, {218, 34, 70, 71});
    CHECK(m.floods.size() == ls.size() * TrackMesh::kFloodFloats);  // (the lights as without it)
    REQUIRE(m.rig.count == 3 * 4);
    const auto span = [&](size_t lamp, int c) {
        float lo = 1e9f, hi = -1e9f;
        for (size_t t = lamp * 4; t < lamp * 4 + 2; ++t)
            for (size_t k = 0; k < 3; ++k) {
                const float v = m.tris[t * TrackMesh::kTriTexels * 4 + k * 4 + size_t(c)];
                lo = std::min(lo, v), hi = std::max(hi, v);
            }
        return hi - lo;
    };
    CHECK(span(0, 2) == 1000.0f);  // along the row, as wide as from lamp to lamp (not 4 x 360)
    CHECK(span(0, 0) == 0.0f);     // flat, facing where it shines
    CHECK(span(0, 1) == 156.0f);   // (as high as the picture's shape says)
    CHECK(span(2, 0) == 560.0f);   // (alone: 4 x 140)
    for (size_t t = 0; t < 12; ++t) {
        const float* q = m.tris.data() + t * TrackMesh::kTriTexels * 4;
        CHECK((int(q[15]) & 7) == 1);
        CHECK((int(q[15]) & TrackMesh::kTexels) != 0);
        CHECK(q[20] == ((t & 2) ? 71.0f : 70.0f));
    }
    CHECK(m.tris[16] == -1.0f);  // (the front's normal, into it)
}
