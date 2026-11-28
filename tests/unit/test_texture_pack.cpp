#include "testing.h"

#include "core/gamedata.h"
#include "core/image.h"
#include "core/texture_pack.h"
#include "core/track.h"

#include <SDL3/SDL.h>

#include <cstring>
#include <filesystem>
#include <set>

TEST_CASE("textures: replacement file names") {
    uint64_t h = 0;
    int f = 0;
    CHECK(scr::parse_texture_name("MAP2_m12_0123456789ab.png", h, f));
    CHECK(h == 0x0123456789abull);
    CHECK(f == -1);
    CHECK(scr::parse_texture_name("whatever_ABCDEF012345_f7.PNG", h, f));
    CHECK(h == 0xabcdef012345ull);
    CHECK(f == 7);
    CHECK(scr::parse_texture_name("_000000000001.png", h, f));
    CHECK(!scr::parse_texture_name("MAP2_m12_0123456789ab.bmp", h, f));
    CHECK(!scr::parse_texture_name("MAP2_m12_0123456789a.png", h, f));    // 11 digits
    CHECK(!scr::parse_texture_name("MAP2_m12_0123456789ag.png", h, f));   // not hex
    CHECK(!scr::parse_texture_name("MAP2_m120123456789ab.png", h, f));    // no underscore
    // anything after the hash (and the frame) is free
    CHECK(scr::parse_texture_name("MAP1_sky_7c2dd7b0efcd_edit.png", h, f));
    CHECK(h == 0x7c2dd7b0efcdull);
    CHECK(f == -1);
    CHECK(scr::parse_texture_name("m169_aea6d602d3f5_f4_v2_final.png", h, f));
    CHECK(h == 0xaea6d602d3f5ull);
    CHECK(f == 4);
    CHECK(scr::hash_name(0x0123456789abull) == "0123456789ab");
}

TEST_CASE("textures: resampling") {
    scr::RgbaImage a;
    a.width = 2;
    a.height = 1;
    a.pixels = {255, 0, 0, 255, 0, 0, 255, 0};  // red, a hole
    const scr::RgbaImage up = scr::resample(a, 4, 2);  // whole multiples: texels repeated
    CHECK(up.width == 4);
    CHECK(up.pixels[0] == 255);
    CHECK(up.pixels[4] == 255);
    CHECK(up.pixels[8 + 3] == 0);
    CHECK(up.pixels[16 + 4] == 255);  // second row
    const scr::RgbaImage down = scr::resample(up, 2, 1);  // and back by box filtering
    CHECK(down.pixels[0] == 255);
    CHECK(down.pixels[3] == 255);
    CHECK(down.pixels[7] == 0);
    const scr::RgbaImage one = scr::resample(a, 1, 1);  // the hole does not darken the colour
    CHECK(one.pixels[0] == 255);
    CHECK(one.pixels[3] == 128);
}

TEST_CASE("textures: a folder of replacements") {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "scr_texture_pack_test";
    fs::remove_all(dir);
    fs::create_directories(dir / "cars" / "AUTO00");
    const auto write = [&](const fs::path& p, int w, int h, uint8_t r) {
        scr::SurfacePtr s(SDL_CreateSurface(w, h, SDL_PIXELFORMAT_RGBA32));
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                uint8_t* o = static_cast<uint8_t*>(s->pixels) + y * s->pitch + x * 4;
                o[0] = r;
                o[1] = 1;
                o[2] = 2;
                o[3] = 255;
            }
        REQUIRE(scr::save_image(s.get(), p.string()));
    };
    write(dir / "a_00000000000a.png", 8, 4, 10);
    write(dir / "cars" / "AUTO00" / "b_00000000000b_f0.png", 4, 4, 20);
    write(dir / "cars" / "AUTO00" / "b_00000000000b_f1.png", 4, 4, 21);
    write(dir / "notes.png", 4, 4, 0);  // not named as a replacement
    const scr::TexturePack p = scr::TexturePack::scan(dir.string());
    CHECK(p.size() == 2);
    CHECK(p.has(0xa));
    CHECK(!p.has(0xc));
    CHECK(p.find(0xc, 0xa) == 0xa);  // by its texels when not by its colours
    CHECK(p.find(0xb, 0xa) == 0xb);
    CHECK(p.find(0xc, 0xd) == 0);
    auto a = p.load(0xa, 3);  // one file: every frame
    REQUIRE(a.has_value());
    CHECK(a->width == 8);
    CHECK(a->height == 4);
    CHECK(a->pixels[0] == 10);
    auto b1 = p.load(0xb, 1);
    REQUIRE(b1.has_value());
    CHECK(b1->pixels[0] == 21);
    CHECK(!p.load(0xb, 2).has_value());  // no file for frame 2
    CHECK(scr::TexturePack::scan((dir / "missing").string()).empty());
    fs::remove_all(dir);
}

TEST_CASE("textures: a car's textures have the same names on every track") {
    auto dir = scr::find_game_dir();
    if (!dir) SKIP("original game data not present");
    std::vector<std::set<uint64_t>> keys;
    for (const char* n : {"MAP1", "MAP2", "MAP3", "MAP6"}) {
        auto p = scr::resolve_game_file(*dir, std::string("GFX/") + n + "H.DAT");
        if (!p) SKIP("track files not present");
        auto t = scr::load_track(*p, n);
        REQUIRE(t.has_value());
        REQUIRE(t->object_textures.size() == t->materials->materials().size());
        std::set<uint64_t> k;
        for (size_t mi = 0; mi < t->object_textures.size(); ++mi)
            if (t->object_textures[mi].object == "AUTO00" && scr::texture_replaceable(t->materials->materials()[mi]))
                k.insert(t->object_textures[mi].key);
        CHECK(k.size() > 10);
        keys.push_back(k);
    }
    // (their texels are not: AUTO00's side panel has a stray texel that differs from track to
    // track, MAP1H m217 / MAP3H m230)
    for (const auto& k : keys) CHECK(k == keys[0]);
    // and every texture's colour hash tells the materials apart about as well as their offsets
    auto p2 = scr::resolve_game_file(*dir, "GFX/MAP2H.DAT");
    auto t2 = scr::load_track(*p2, "MAP2");
    std::set<uint64_t> colours;
    size_t n = 0;
    for (const auto& m : t2->materials->materials())
        if (scr::texture_replaceable(m)) {
            ++n;
            colours.insert(scr::texture_hash(*t2->materials, m, t2->palette));
        }
    CHECK(colours.size() * 10 >= n * 8);
}