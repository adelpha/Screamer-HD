// objexport: a track's objects near a spot, and one of them as a Wavefront .obj named as a
// replacement for it would be (core/model_replace.h), to model the replacement on.
//
// Usage: objexport TRACK [--data DIR] [--detail H|L] [--near X,Z[,R]] [--object N [--out DIR]]
//   --near    the placements within R (default 6000) of the spot: their objects, keys and materials
//   --object  writes the object to DIR (default .) as TRACK_object<N>_<key>.obj

#include "core/gamedata.h"
#include "core/model_replace.h"
#include "core/texture_pack.h"
#include "core/track.h"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>

using namespace scr;

int main(int argc, char** argv) {
    std::string data, name, out = ".", detail = "H";
    int object = -1;
    double nx = 0, nz = 0, nr = 6000;
    bool near = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--data" && i + 1 < argc) data = argv[++i];
        else if (a == "--out" && i + 1 < argc) out = argv[++i];
        else if (a == "--detail" && i + 1 < argc) detail = argv[++i];
        else if (a == "--object" && i + 1 < argc) object = std::atoi(argv[++i]);
        else if (a == "--near" && i + 1 < argc) {
            near = std::sscanf(argv[++i], "%lf,%lf,%lf", &nx, &nz, &nr) >= 2;
        } else if (name.empty() && a[0] != '-') name = a;
        else name = "?";
    }
    if (name.empty() || name == "?" || (!near && object < 0)) {
        std::fprintf(stderr, "usage: objexport TRACK [--data DIR] [--detail H|L] [--near X,Z[,R]] [--object N [--out DIR]]\n");
        return 2;
    }
    const auto game = find_game_dir(data);
    const auto file = game ? resolve_game_file(*game, "GFX/" + name + detail + ".DAT") : std::nullopt;
    const auto track = file ? load_track(*file, name) : std::nullopt;
    if (!track || !track->materials) {
        std::fprintf(stderr, "objexport: cannot read %s\n", name.c_str());
        return 1;
    }
    const MaterialLibrary& lib = *track->materials;
    if (near) {
        std::map<int, int> count;
        for (const Placement& p : track->placements) ++count[p.object];
        for (size_t i = 0; i < track->placements.size(); ++i) {
            const Placement& p = track->placements[i];
            const double d = std::hypot(p.x - nx, p.z - nz);
            if (d > nr || p.object < 0 || size_t(p.object) >= track->objects.size()) continue;
            const Model& m = track->objects[size_t(p.object)];
            size_t faces = 0;
            std::set<std::string> mats;
            for (const Part& pt : m.parts) {
                faces += pt.faces.size();
                for (const Face& f : pt.faces)
                    if (const Material* mat = lib.find(f.material)) mats.insert(material_obj_name(lib, *mat, track->palette));
            }
            std::printf("placement %zu: object %d (key %s, placed %d times), slot %d, at %d %d %d, turned %d %d %d, %.0f away; %zu parts, %zu faces:", i, p.object,
                        hash_name(object_key(m)).c_str(), count[p.object], p.slot, p.x, p.y, p.z, p.ax, p.ay, p.az, d, m.parts.size(), faces);
            for (const auto& s : mats) std::printf(" %s", s.c_str());
            std::printf("\n");
        }
    }
    if (object >= 0) {
        if (size_t(object) >= track->objects.size()) {
            std::fprintf(stderr, "objexport: %s has %zu objects\n", name.c_str(), track->objects.size());
            return 1;
        }
        const Model& m = track->objects[size_t(object)];
        const std::string base = name + "_object" + std::to_string(object) + "_" + hash_name(object_key(m));
        const std::string path = (std::filesystem::path(out) / (base + ".obj")).string();
        std::ofstream f(path);
        f << object_to_obj(m, lib, track->palette, name + detail + " object " + std::to_string(object));
        if (!f) {
            std::fprintf(stderr, "objexport: cannot write %s\n", path.c_str());
            return 1;
        }
        std::printf("%s\n", path.c_str());
    }
    return 0;
}
