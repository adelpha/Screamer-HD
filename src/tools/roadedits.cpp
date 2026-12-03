// roadedits: finds the track edits (core/track_edit.h) that change how the road looks, its
// driven surface or its painted lines, and writes the edits without them.
//
// Usage: roadedits TRACK EDITS.TXT [--data DIR] [--out FILE] [--list] [--keep-edges]
//   TRACK         MAP1 ... (the track file GFX/<TRACK>H.DAT)
//   --out         the edits without the road's (the copies left numbered anew)
//   --list        every road edit, as in the file
//   --keep-edges  keep the corners at the road's edges (also corners of walls, kerbs, verges)

#include "core/gamedata.h"
#include "core/track.h"
#include "core/track_edit.h"

#include <cstdio>
#include <string>

using namespace scr;

int main(int argc, char** argv) {
    std::string data, name, in, out;
    bool list = false, keep_edges = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--data" && i + 1 < argc) data = argv[++i];
        else if (a == "--out" && i + 1 < argc) out = argv[++i];
        else if (a == "--list") list = true;
        else if (a == "--keep-edges") keep_edges = true;
        else if (name.empty() && a[0] != '-') name = a;
        else if (in.empty() && a[0] != '-') in = a;
        else name = "?";
    }
    if (name.empty() || in.empty() || name == "?") {
        std::fprintf(stderr, "usage: roadedits TRACK EDITS.TXT [--data DIR] [--out FILE] [--list] [--keep-edges]\n");
        return 2;
    }
    const auto game = find_game_dir(data);
    const auto file = game ? resolve_game_file(*game, "GFX/" + name + "H.DAT") : std::nullopt;
    const auto track = file ? load_track(*file, name) : std::nullopt;
    if (!track) {
        std::fprintf(stderr, "roadedits: cannot read %s\n", name.c_str());
        return 1;
    }
    TrackEdits edits;
    edits.track = name + "H";
    edits.placements = track->placements.size();
    std::string error;
    if (!edits.load(in, &error)) {
        std::fprintf(stderr, "roadedits: %s: %s\n", in.c_str(), error.c_str());
        return 1;
    }
    RoadEdits road = find_road_edits(*track, edits);
    const char* kinds[] = {"split", "point", "hide", "copy", "tile", "turn"};
    int total[6]{}, on_road[6]{};
    for (size_t i = 0; i < edits.ops.size(); ++i) {
        const MeshOp& op = edits.ops[i];
        ++total[op.kind];
        if (!road.ops[i]) continue;
        ++on_road[op.kind];
        if (list) std::printf("%s %d %d %d / %d %d %d\n", kinds[op.kind], op.placement, op.part, op.face, op.at[0], op.at[1], op.at[2]);
    }
    for (int k = 0; k < 6; ++k)
        if (total[k]) std::printf("%-6s %5d, on the road %5d\n", kinds[k], total[k], on_road[k]);
    std::printf("corner %5zu, on the road %5zu (at its edges %zu)\n", edits.corners.size(), road.corners.size(), road.edges.size());
    if (keep_edges)
        for (const auto& k : road.edges) road.corners.erase(k);
    if (list)
        for (const auto& k : road.corners) {
            const auto& d = edits.corners.at(k);
            std::printf("corner %d %d %d %d %g %g %g%s\n", k.placement, k.spot[0], k.spot[1], k.spot[2], double(d[0]), double(d[1]), double(d[2]),
                        road.edges.count(k) ? " (edge)" : "");
        }
    if (!out.empty()) {
        const TrackEdits kept = without_road_edits(*track, edits, road);
        if (!kept.save(out)) {
            std::fprintf(stderr, "roadedits: cannot write %s\n", out.c_str());
            return 1;
        }
        std::printf("wrote %s: %zu operations, %zu corners\n", out.c_str(), kept.ops.size(), kept.corners.size());
    }
    return 0;
}
