#include "testing.h"

#include "core/gamedata.h"
#include "core/track.h"
#include "core/track_mesh.h"

#include <cmath>
#include <string>

using namespace scr;

// The panes of glass (material types 12 and 13) come apart from the solid triangles, and leave nothing
// to the CPU.
TEST_CASE("glass panes: MAP5's in the track mesh, apart from what is solid; none on the other tracks") {
    const auto dir = find_game_dir({});
    if (!dir) SKIP("original game data not present");
    for (const char* name : {"MAP1", "MAP4", "MAP5"}) {
        const auto file = resolve_game_file(*dir, "GFX/" + std::string(name) + "H.DAT");
        if (!file) SKIP("track not present");
        const auto track = load_track(*file, name);
        REQUIRE(track.has_value());
        REQUIRE(track->materials.has_value());
        TrackMesh mesh;
        build_track_mesh(*track, {}, mesh);
        const auto type = [&](const float* v) { return int(v[20]) < 0 ? 0 : track->materials->materials()[size_t(v[20])].type; };
        const size_t step = size_t(TrackMesh::kTriTexels) * 4;
        CHECK((mesh.pane_count() > 0) == (std::string(name) == "MAP5"));
        bool solid = true, panes = true, across = true;
        for (size_t t = 0; t < mesh.tris.size(); t += step) solid = solid && type(mesh.tris.data() + t) >> 1 != 6;
        for (size_t t = 0; t < mesh.panes.size(); t += step) {
            const float* v = mesh.panes.data() + t;
            panes = panes && type(v) >> 1 == 6;
            across = across && std::fabs(v[16] * v[16] + v[17] * v[17] + v[18] * v[18] - 1.0f) < 0.01f;
        }
        CHECK(solid);
        CHECK(panes);
        CHECK(across);  // (a normal, for what they reflect)
        size_t count = 0;
        for (const auto& r : mesh.pane_ranges) count += r.count;
        CHECK(count == mesh.pane_count());
    }
}
