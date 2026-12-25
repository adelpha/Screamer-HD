#include "testing.h"

#include "core/gamedata.h"
#include "core/image.h"
#include "core/texture_pack.h"
#include "core/track.h"

#include <SDL3/SDL.h>

#include <cstring>
#include <filesystem>
#include <fstream>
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
    CHECK(p.studio().empty());
    CHECK(scr::TexturePack::scan((dir / "missing").string()).empty());
    // studio.png in the folder itself (not below it) is the car select's surroundings
    fs::create_directories(dir / "only" / "below");
    write(dir / "only" / "below" / "studio.png", 4, 2, 5);
    CHECK(scr::TexturePack::scan((dir / "only").string()).empty());
    write(dir / "only" / "Studio.PNG", 4, 2, 5);
    CHECK(!scr::TexturePack::scan((dir / "only").string()).empty());
    CHECK(!scr::TexturePack::scan((dir / "only").string()).studio().empty());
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
TEST_CASE("textures: tint layers in replacement names") {
    uint64_t h = 0;
    int f = 0, layer = 0;
    CHECK(scr::parse_texture_name("MV_mauto_21_paint2_08693aaa1e6d_f4_tint3.png", h, f, &layer));
    CHECK(h == 0x08693aaa1e6dull);
    CHECK(f == 4);
    CHECK(layer == 3);
    CHECK(scr::parse_texture_name("MV_mauto_00_42bd6ae8d27d_f0_tint2_number.png", h, f, &layer));
    CHECK(layer == 2);
    CHECK(scr::parse_texture_name("x_42bd6ae8d27d_notint.png", h, f, &layer));
    CHECK(f == -1);
    CHECK(layer == 0);
    CHECK(scr::parse_texture_name("x_42bd6ae8d27d_f0_tint9.png", h, f, &layer));  // (no group 9)
    CHECK(layer == -1);
    CHECK(scr::parse_texture_name("brx_00_6e4d9112dcfb_f1_tintwheel.png", h, f, &layer));
    CHECK(layer == scr::kTintWheels);
    CHECK(f == 1);
    CHECK(scr::parse_texture_name("rauto_16_paint1_f4a6531cc1f7_f0_glow.png", h, f, &layer));
    CHECK(layer == scr::kGlowLayer);
    CHECK(scr::parse_texture_name("MAP4_m40_4ec334584b02_f1_fullbright.png", h, f, &layer));
    CHECK(layer == scr::kFullbrightLayer);
    CHECK(f == 1);
    CHECK(scr::parse_texture_name("MAP4_m129_9785c5c3a6a1_f0_bloom.png", h, f, &layer));
    CHECK(layer == scr::kBloomLayer);
    CHECK(f == 0);
    CHECK(scr::parse_texture_name("MAP4_m40_4ec334584b02_fullbright_sign.png", h, f, &layer));
    CHECK(layer == scr::kFullbrightLayer);
    CHECK(f == -1);
    CHECK(scr::parse_texture_name("MV_mauto_01_paint1_fadd85043b53_f0_tint1_gloss.png", h, f, &layer));
    CHECK(layer == scr::kGlossLayer);
    CHECK(scr::parse_texture_name("MV_mauto_01_paint1_fadd85043b53_f0_notint_gloss.png", h, f, &layer));
    CHECK(layer == scr::kGlossLayer);
    CHECK(scr::parse_texture_name("MV_mauto_00_paint1_42bd6ae8d27d_f0_gloss.png", h, f, &layer));
    CHECK(layer == scr::kGlossLayer);
    CHECK(f == 0);
    CHECK(scr::parse_texture_name("x_42bd6ae8d27d_f0_edit.png", h, f, &layer));
    CHECK(layer == -1);
}

TEST_CASE("textures: files for one track alone") {
    uint64_t h = 0;
    int f = 0, layer = 0, track = 0;
    CHECK(scr::parse_texture_name("MV_mauto_01_paint1_MAP4_fadd85043b53_f0_fullbright.png", h, f, &layer, &track));
    CHECK(h == 0xfadd85043b53ull);
    CHECK(layer == scr::kFullbrightLayer);
    CHECK(track == 4);
    CHECK(scr::parse_texture_name("MAP4_m40_4ec334584b02_f1_fullbright.png", h, f, &layer, &track));
    CHECK(track == 0);
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "scr_texture_pack_track_test";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const auto write = [&](const char* name, int w) {
        scr::SurfacePtr s(SDL_CreateSurface(w, 4, SDL_PIXELFORMAT_RGBA32));
        SDL_FillSurfaceRect(s.get(), nullptr, 0xffffffffu);
        REQUIRE(scr::save_image(s.get(), (dir / name).string()));
    };
    write("a_00000000000a_f0_tint1.png", 4);
    write("a_00000000000a_f4_tint1.png", 4);
    write("a_00000000000a_f0_gloss.png", 4);
    write("a_MAP4_00000000000a_f0_gloss.png", 8);
    write("a_MAP4_00000000000a_f0_fullbright.png", 4);
    write("b_MAP4_00000000000b_fullbright.png", 4);
    write("c_00000000000c_f0_tint1.png", 4);
    write("c_MAP4_00000000000c.png", 8);
    const scr::TexturePack p = scr::TexturePack::scan(dir.string());
    CHECK(p.size() == 3);
    const uint64_t day = p.find(1, 0xa, 2), night = p.find(1, 0xa, 4);
    CHECK(day == 0xa);
    CHECK(night != day);
    CHECK(!p.has_fullbright(day, 0));
    CHECK(p.has_fullbright(night, 0));
    CHECK(p.load_gloss(day, 0)->width == 4);
    CHECK(p.load_gloss(night, 0)->width == 8);  // (its own wins)
    CHECK(p.has_layers(night, 0));              // (and the picture is the one for every track)
    CHECK(p.has_layers(night, 4));
    CHECK(p.find(1, 0xb, 2) == 0);  // (nothing there but MAP4's)
    CHECK(p.has_fullbright(p.find(1, 0xb, 4), 3));
    CHECK(p.has_layers(p.find(1, 0xc, 2), 0));
    CHECK(!p.has_layers(p.find(1, 0xc, 4), 0));  // (a picture of its own instead of the layers)
    CHECK(p.load(p.find(1, 0xc, 4), 0)->width == 8);
    fs::remove_all(dir);
}

TEST_CASE("textures: tints.txt and the tint of a grey") {
    const scr::TintTable t = scr::parse_tints("# the player's paint\nAUTO00 1=#1040e0 2=#FFD000\nauto03/2 3=#00ff00  # green\nAUTO09 1=#ffffff\nAUTO01 5=#ffffff 1=#12345\nAUTO04/2 W=#102030\nAUTO05 W=#405060\n");
    CHECK((t.get(0, 0, 1) == scr::Rgb8{0x10, 0x40, 0xe0}));
    CHECK((t.get(0, 0, 2) == scr::Rgb8{0xff, 0xd0, 0x00}));
    CHECK(!t.get(0, 1, 1).has_value());
    CHECK((t.get(3, 1, 3) == scr::Rgb8{0, 0xff, 0}));
    CHECK(!t.get(1, 0, 1).has_value());  // (a short colour, and no group 5)
    CHECK(!t.get(4, 0, scr::kTintWheels).has_value());  // (the wheels: the car given, or both)
    CHECK((t.get(4, 1, scr::kTintWheels) == scr::Rgb8{0x10, 0x20, 0x30}));
    CHECK((t.get(5, 0, scr::kTintWheels) == scr::Rgb8{0x40, 0x50, 0x60}));
    CHECK((t.get(5, 1, scr::kTintWheels) == scr::Rgb8{0x40, 0x50, 0x60}));
    // the group's average grey is the colour; darker darker; white white
    const scr::Rgb8 c{200, 100, 50};
    CHECK(scr::tint_texel(80, 80.0, c) == c);
    CHECK((scr::tint_texel(40, 80.0, c) == scr::Rgb8{100, 50, 25}));
    CHECK((scr::tint_texel(255, 80.0, c) == scr::Rgb8{255, 255, 255}));
    CHECK((scr::tint_texel(0, 80.0, c) == scr::Rgb8{0, 0, 0}));
    CHECK(scr::tint_presets().size() > 20);
    CHECK(std::string(scr::tint_presets()[0].name) == "STOCK");
}

TEST_CASE("textures: hue layers turn their colours round to the colour picked") {
    // a layer from yellow to dark orange, picked blue: blues the same steps apart
    scr::HueStat st;
    const scr::Rgb8 yellow{255, 200, 0}, orange{200, 80, 0};
    st.add(yellow);
    st.add(orange);
    const scr::Rgb8 blue{0, 80, 255};
    const scr::Rgb8 a = scr::hue_texel(yellow, st, blue), b = scr::hue_texel(orange, st, blue);
    CHECK(a.b > a.r);
    CHECK(b.b > b.r);
    CHECK(b.g > a.g);                  // (the two a turn of the wheel apart, as they were: the orange nearer cyan)
    CHECK(a.b > b.b);                  // (the yellow brighter, as it was)
    // the mean colour itself comes out as the colour picked
    scr::HueStat one;
    one.add({200, 100, 50});
    const scr::Rgb8 c = scr::hue_texel({200, 100, 50}, one, blue);
    CHECK(std::abs(int(c.r) - blue.r) <= 2);
    CHECK(std::abs(int(c.g) - blue.g) <= 2);
    CHECK(std::abs(int(c.b) - blue.b) <= 2);
}

TEST_CASE("textures: tint layers win over a plain file for their frame") {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "scr_texture_tint_test";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const auto write = [&](const fs::path& p, uint8_t v, uint8_t a) {
        scr::SurfacePtr s(SDL_CreateSurface(4, 2, SDL_PIXELFORMAT_RGBA32));
        for (int y = 0; y < 2; ++y)
            for (int x = 0; x < 4; ++x) {
                uint8_t* o = static_cast<uint8_t*>(s->pixels) + y * s->pitch + x * 4;
                o[0] = o[1] = o[2] = v;
                o[3] = x < 2 ? a : uint8_t(255 - a);
            }
        REQUIRE(scr::save_image(s.get(), p.string()));
    };
    write(dir / "a_00000000000a_f0.png", 10, 255);
    write(dir / "a_00000000000a_f0_tint1.png", 100, 255);
    write(dir / "a_00000000000a_f0_notint.png", 200, 0);
    write(dir / "a_00000000000a_f4.png", 30, 255);
    {
        std::ofstream(dir / "tints.txt") << "AUTO02 1=#ff0000\n";
    }
    const scr::TexturePack p = scr::TexturePack::scan(dir.string());
    CHECK(p.has(0xa));
    CHECK(p.has_layers(0xa, 0));
    CHECK(!p.has_layers(0xa, 4));
    CHECK(p.has_frame(0xa, 0));
    CHECK(p.path(0xa, 0).find("_f0.png") == std::string::npos);  // (the plain file for frame 0 is not used)
    CHECK(!p.path(0xa, 4).empty());
    write(dir / "g_00000000000b_f0_gloss.png", 128, 255);
    {
        // a gloss map alone replaces nothing
        const scr::TexturePack q = scr::TexturePack::scan(dir.string());
        CHECK(q.has(0xb));
        CHECK(q.has_gloss(0xb, 0));
        CHECK(!q.has_gloss(0xb, 4));
        CHECK(!q.has_frame(0xb, 0));
        CHECK(!q.load(0xb, 0).has_value());
        CHECK(q.load_gloss(0xb, 0).has_value());
    }
    const auto layers = p.load_layers(0xa, 0);
    REQUIRE(layers.size() == 2);
    CHECK((p.tints().get(2, 0, 1) == scr::Rgb8{255, 0, 0}));
    fs::remove_all(dir);
}

TEST_CASE("textures: _light maps, read as _emit's, apart from them") {
    namespace fs = std::filesystem;
    uint64_t h = 0;
    int f = 0, layer = -1;
    CHECK(scr::parse_texture_name("MAP4_m40_0123456789ab_f2_light.png", h, f, &layer));
    CHECK(h == 0x0123456789abull);
    CHECK(f == 2);
    CHECK(layer == scr::kLightLayer);
    CHECK(scr::parse_texture_name("MAP4_m40_0123456789ab_emit.png", h, f, &layer));
    CHECK(layer == scr::kEmitLayer);
    const fs::path dir = fs::temp_directory_path() / "scr_texture_light_test";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const auto write = [&](const fs::path& p, uint8_t r) {
        scr::SurfacePtr s(SDL_CreateSurface(4, 4, SDL_PIXELFORMAT_RGBA32));
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 4; ++x) {
                uint8_t* o = static_cast<uint8_t*>(s->pixels) + y * s->pitch + x * 4;
                o[0] = r;
                o[1] = o[2] = 0;
                o[3] = 255;
            }
        REQUIRE(scr::save_image(s.get(), p.string()));
    };
    write(dir / "a_00000000000a_light.png", 200);      // one for every frame
    write(dir / "b_00000000000b_f1_light.png", 90);    // frame 1's
    write(dir / "b_00000000000b_f1_emit.png", 30);
    const scr::TexturePack p = scr::TexturePack::scan(dir.string());
    CHECK(p.has(0xa));
    CHECK(p.has_light(0xa, 5));
    CHECK(!p.has_emit(0xa, 5));
    CHECK(p.has_light(0xb, 1));
    CHECK(!p.has_light(0xb, 0));
    CHECK(p.own_light(0xb, 1));
    auto a = p.load_light(0xa, 3);
    REQUIRE(a.has_value());
    CHECK(a->pixels[0] == 200);
    auto bl = p.load_light(0xb, 1);
    auto be = p.load_emit(0xb, 1);
    REQUIRE(bl.has_value());
    REQUIRE(be.has_value());
    CHECK(bl->pixels[0] == 90);
    CHECK(be->pixels[0] == 30);
    fs::remove_all(dir);
}

TEST_CASE("textures: a frame's maps add to the ones for all frames") {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "scr_texture_allframes_test";
    fs::remove_all(dir);
    fs::create_directories(dir);
    // (texel 0 lit in the one for all frames, texel 1 in the frame's own; size 4 or 8)
    const auto write = [&](const fs::path& p, int size, int lit, uint8_t r) {
        scr::SurfacePtr s(SDL_CreateSurface(size, size, SDL_PIXELFORMAT_RGBA32));
        for (int y = 0; y < size; ++y)
            for (int x = 0; x < size; ++x) {
                uint8_t* o = static_cast<uint8_t*>(s->pixels) + y * s->pitch + x * 4;
                const bool on = y == 0 && x * 4 / size == lit;
                o[0] = on ? r : 0;
                o[1] = o[2] = 0;
                o[3] = on ? 255 : 0;
            }
        REQUIRE(scr::save_image(s.get(), p.string()));
    };
    write(dir / "a_00000000000a_fullbright.png", 4, 0, 255);
    write(dir / "a_00000000000a_f1_fullbright.png", 8, 1, 255);
    write(dir / "a_00000000000a_emit.png", 4, 0, 200);
    write(dir / "a_00000000000a_f1_emit.png", 4, 1, 90);
    write(dir / "a_00000000000a_bloom.png", 4, 0, 200);
    write(dir / "a_00000000000a_f1_bloom.png", 4, 1, 90);
    const scr::TexturePack p = scr::TexturePack::scan(dir.string());
    auto fb = p.load_fullbright(0xa, 1);
    REQUIRE(fb.has_value());
    CHECK(fb->width == 8);                  // (the frame's size)
    CHECK(fb->pixels[3] == 255);            // the one for all frames'
    CHECK(fb->pixels[2 * 4 + 3] == 255);    // the frame's own
    CHECK(fb->pixels[6 * 4 + 3] == 0);
    auto f0 = p.load_fullbright(0xa, 0);    // (no map of its own: the one for all)
    REQUIRE(f0.has_value());
    CHECK(f0->pixels[3] == 255);
    CHECK(f0->pixels[4 + 3] == 0);
    auto em = p.load_emit(0xa, 1);
    REQUIRE(em.has_value());
    CHECK(em->pixels[0] == 200);
    CHECK(em->pixels[4] == 90);
    auto bl = p.load_bloom(0xa, 1);
    REQUIRE(bl.has_value());
    CHECK(bl->pixels[0] == 200);
    CHECK(bl->pixels[4] == 90);
    fs::remove_all(dir);
}

TEST_CASE("textures: the floodlights' picture, by its track's name") {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "scr_texture_floodframe_test";
    fs::remove_all(dir);
    fs::create_directories(dir / "tracks" / "MAP4");
    // grey, a lamp (white) at its first texel, its last texel clear
    const auto write = [&](const fs::path& p, bool bloom) {
        scr::SurfacePtr s(SDL_CreateSurface(6, 2, SDL_PIXELFORMAT_RGBA32));
        for (int y = 0; y < 2; ++y)
            for (int x = 0; x < 6; ++x) {
                uint8_t* o = static_cast<uint8_t*>(s->pixels) + y * s->pitch + x * 4;
                const bool lamp = x == 0 && y == 0;
                o[0] = o[1] = o[2] = lamp || bloom ? 255 : 80;
                o[3] = bloom ? (lamp ? 128 : 0) : x == 5 && y == 1 ? 0 : 255;
            }
        REQUIRE(scr::save_image(s.get(), p.string()));
    };
    write(dir / "tracks" / "MAP4" / "MAP4_floodframe.png", false);
    const auto plain = scr::TexturePack::scan(dir.string()).load_flood_frame("MAP4");
    REQUIRE(plain != nullptr);
    CHECK(plain->bloom.pixels.empty());
    CHECK(plain->bright.pixels[3] == 0);
    write(dir / "tracks" / "MAP4" / "MAP4_floodframe_bloom.png", true);
    const scr::TexturePack p = scr::TexturePack::scan(dir.string());
    CHECK(!p.empty());
    CHECK(p.load_flood_frame("MAP1") == nullptr);
    const auto f = p.load_flood_frame("MAP4");
    REQUIRE(f != nullptr);
    CHECK(f->color.width == 6);
    CHECK(f->color.pixels[(6 + 5) * 4 + 3] == 0);
    CHECK(f->bloom.pixels[0] == 128);
    CHECK(f->bright.pixels[3] == 255);  // (the lamp shows unlit)
    CHECK(f->bright.pixels[7] == 0);
    CHECK(f->back.pixels[0] < 60);      // (dark from behind)
    CHECK(f->back.pixels[4] == 80);
    fs::remove_all(dir);
}
