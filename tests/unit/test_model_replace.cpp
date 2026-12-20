#include "testing.h"

#include "core/gamedata.h"
#include "core/image.h"
#include "core/model_replace.h"
#include "core/texture_pack.h"
#include "core/track.h"

#include <SDL3/SDL.h>

#include <cstring>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

TEST_CASE("models: MAP4's street lamp replaced by a model from the texture folder") {
    auto dir = scr::find_game_dir();
    if (!dir) SKIP("original game data not present");
    auto path = scr::resolve_game_file(*dir, "GFX/MAP4H.DAT");
    REQUIRE(path.has_value());
    auto t = scr::load_track(*path, "MAP4");
    REQUIRE(t.has_value());
    // (the key is in the file names: it must never change)
    REQUIRE(t->objects.size() > 260);
    CHECK(scr::hash_name(scr::object_key(t->objects[260])) == "7830290e356b");
    CHECK(scr::object_key(t->objects[205]) != scr::object_key(t->objects[260]));

    const fs::path pack = fs::temp_directory_path() / "scr_model_replace_test";
    fs::remove_all(pack);
    fs::create_directories(pack / "models");
    {
        // a picture with a hole, and a box (one face of 8 corners) with one face in the track's material 213
        scr::SurfacePtr s(SDL_CreateSurface(64, 32, SDL_PIXELFORMAT_RGBA32));
        REQUIRE(s);
        for (int y = 0; y < 32; ++y)
            for (int x = 0; x < 64; ++x) {
                uint8_t* p = static_cast<uint8_t*>(s->pixels) + y * s->pitch + x * 4;
                p[0] = 200, p[1] = 40, p[2] = 40, p[3] = x < 4 ? 0 : 255;
            }
        REQUIRE(scr::save_image(s.get(), (pack / "models" / "Red.png").string()));
        std::ofstream o(pack / "models" / "lamp_7830290e356b.obj");
        o << "v 0 0 0\nv 100 0 0\nv 100 100 0\nv 0 100 0\nv 0 0 100\nvt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\n"
             "usemtl red\nf 1/1 2/2 3/3 4/4\nf -5/1 -4/2 -3/3\n"
             "usemtl 213_7db0a217b6aa_58x100_t14\nf 1 2 5\n"
             "v 0 0 200\nv 30 0 200\nv 60 10 200\nv 70 40 200\nv 60 70 200\nv 30 80 200\nv 0 70 200\nv -10 40 200\n"
             "usemtl red\nf 6 7 8 9 10 11 12 13\n";
    }
    const scr::TexturePack p = scr::TexturePack::scan(pack.string());
    REQUIRE(p.models().size() == 1);
    CHECK(p.has(scr::model_texture_key("red")));
    const size_t materials = t->materials->materials().size();
    CHECK(scr::replace_models(*t, p) == 1);
    const scr::Model& m = t->objects[260];
    REQUIRE(m.parts.size() == 1);
    CHECK(m.parts[0].faces.size() == 3 + 6);  // (the eight corners: six triangles)
    REQUIRE(t->materials->materials().size() == materials + 1);
    const scr::Material& red = t->materials->materials().back();
    CHECK(red.type == 3);  // (a hole: transparent)
    CHECK(red.width == 64);
    CHECK(t->object_textures.back().key == scr::model_texture_key("red"));
    CHECK(m.parts[0].faces[2].material == 213 * 16);
    // the first face, mirrored back into the game's axes: corner (100, 0, 0) at x -100, the normal pointing in
    CHECK(m.parts[0].vertices[1].x == -100);
    // a second time: nothing is the object any more
    CHECK(scr::replace_models(*t, p) == 0);
    fs::remove_all(pack);
}
