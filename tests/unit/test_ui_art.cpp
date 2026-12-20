#include "testing.h"

#include "core/archive.h"
#include "core/framebuffer.h"
#include "core/gamedata.h"
#include "core/hud.h"
#include "core/image.h"
#include "core/pcx.h"
#include "core/ui_art.h"

#include <SDL3/SDL.h>

#include <cstring>
#include <filesystem>
#include <set>

namespace {

void save_png(const scr::RgbaImage& img, const std::filesystem::path& p) {
    scr::SurfacePtr s(SDL_CreateSurface(img.width, img.height, SDL_PIXELFORMAT_RGBA32));
    for (int y = 0; y < img.height; ++y)
        std::memcpy(static_cast<uint8_t*>(s->pixels) + y * s->pitch, &img.pixels[size_t(y) * size_t(img.width) * 4], size_t(img.width) * 4);
    scr::save_image(s.get(), p.string());
}

scr::RgbaImage flat(int w, int h, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    scr::RgbaImage img;
    img.width = w;
    img.height = h;
    for (int i = 0; i < w * h; ++i) img.pixels.insert(img.pixels.end(), {r, g, b, a});
    return img;
}

struct TempDir {
    std::filesystem::path path;
    explicit TempDir(const char* name) : path(std::filesystem::temp_directory_path() / name) {
        std::filesystem::remove_all(path);
        std::filesystem::create_directories(path / "ui");
    }
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

// A sheet of one 4x2 sprite (index 5 all over).
scr::HudSprites one_sprite() {
    scr::HudSprites s;
    s.sprites.push_back({0, 0, 4, 2, 0});
    s.data.assign(8, 5);
    s.sheet = scr::UiSheet::GameSprites;
    return s;
}

} // namespace

TEST_CASE("ui art: names and keys") {
    CHECK(scr::ui_base_name("menu1l.pcx") == "MENU1");
    CHECK(scr::ui_base_name("IMPLET_H.PKC") == "IMPLET");
    CHECK(scr::ui_base_name("COCK00AL.PKC") == "COCK00A");
    // every graphic has a number of its own
    std::set<uint64_t> keys;
    size_t n = 0;
    const auto add = [&](uint64_t k) {
        CHECK(k != 0);
        CHECK((k >> 48) == 0);
        keys.insert(k);
        ++n;
    };
    for (const auto& s : scr::ui_backdrop_names()) add(scr::ui_picture_key(s));
    for (const auto& s : scr::ui_overlay_names()) add(scr::ui_picture_key(s));
    for (auto sheet : {scr::UiSheet::MenuSprites, scr::UiSheet::GameSprites, scr::UiSheet::LogoSprites})
        for (int i = 0; i < 128; ++i) add(scr::ui_sprite_key(sheet, i));
    for (auto sheet : {scr::UiSheet::MenuFont, scr::UiSheet::GameFont, scr::UiSheet::AttrFont})
        for (int f = 0; f < 8; ++f)
            for (int m = 0; m < 16; ++m)
                for (int c = 32; c < 128; ++c) add(scr::ui_glyph_key(sheet, f, c, m));
    CHECK(keys.size() == n);
    // these are the names of people's files: they must never change
    CHECK(scr::hash_name(scr::ui_picture_key("MENU1")) == "dddfa840edbf");
    CHECK(scr::hash_name(scr::ui_sprite_key(scr::UiSheet::GameSprites, 0)) == "48ca9c7fabf5");
    CHECK(scr::hash_name(scr::ui_glyph_key(scr::UiSheet::MenuFont, 3, 'A', 2)) == "c85a0e199b0b");
}

TEST_CASE("ui art: scaling") {
    scr::RgbaImage a = flat(2, 1, 200, 100, 0, 255);
    a.pixels[7] = 0;  // the right pixel is see-through
    const scr::UiPicture hard = scr::ui_scale(a, 4, 2, true);
    CHECK(hard.px[0] == 200);
    CHECK(hard.px[4 + 3] == 255);
    CHECK(hard.px[8 + 3] == 0);
    CHECK(hard.px[8] == 0);  // (premultiplied)
    const scr::UiPicture soft = scr::ui_scale(a, 8, 1, false);
    CHECK(soft.px[3] == 255);
    CHECK(soft.px[4 * 4 + 3] > 0);
    CHECK(soft.px[4 * 4 + 3] < 255);
    CHECK(soft.px[7 * 4 + 3] == 0);
    // the same size: as it is, and large flat areas stay flat scaled down
    const scr::UiPicture same = scr::ui_scale(flat(5, 5, 10, 20, 30, 255), 5, 5, false);
    CHECK(same.px[0] == 10);
    const scr::UiPicture down = scr::ui_scale(flat(90, 70, 10, 20, 30, 255), 33, 17, false);
    bool ok = true;
    for (size_t i = 0; i < down.px.size(); i += 4) ok = ok && down.px[i] == 10 && down.px[i + 1] == 20 && down.px[i + 2] == 30 && down.px[i + 3] == 255;
    CHECK(ok);
    for (uint8_t k : down.kind) CHECK(k == scr::UiPicture::kSolid);
}

TEST_CASE("ui art: replacements go into the plane and what is drawn later takes it away") {
    TempDir dir("screamer_test_ui_art");
    save_png(flat(40, 20, 200, 100, 50, 128), dir.path / "ui" / ("GAME_00_" + scr::hash_name(scr::ui_sprite_key(scr::UiSheet::GameSprites, 0)) + ".png"));
    auto pack = std::make_shared<const scr::TexturePack>(scr::TexturePack::scan(dir.path.string()));
    const auto art = scr::UiArt::make(pack);
    REQUIRE(art != nullptr);
    CHECK(art->size() == 1);
    CHECK(art->in_race());
    CHECK(art->sprite(scr::UiSheet::GameSprites, 0) != 0);
    CHECK(art->sprite(scr::UiSheet::MenuSprites, 0) == 0);
    const scr::HudSprites s = one_sprite();

    scr::Framebuffer plain(640, 400), fb(640, 400);
    plain.set_layered(true);
    plain.clear_layer();
    scr::HudSurface(plain).sprite(s, 0, 10, 10);
    CHECK(plain.plane() == nullptr);  // no replacements: no plane
    CHECK(plain.at(20, 20) == 5);

    fb.set_layered(true);
    fb.art = art;
    fb.clear_layer();
    scr::HudSurface hs(fb);
    hs.sprite(s, 0, 10, 10);
    REQUIRE(fb.plane() != nullptr);
    const auto at = [&](int x, int y) { return fb.plane() + (size_t(y) * 640 + size_t(x)) * 4; };
    CHECK(fb.at(20, 20) == 0);  // the original is not drawn under it
    CHECK(fb.cover()[20 * 640 + 20] == 0);
    CHECK(at(20, 20)[3] == 128);
    CHECK(at(20, 20)[0] == 100);  // (premultiplied)
    CHECK(at(27, 23)[3] == 128);  // it fills the original's place: 4x2 at (10, 10), doubled
    CHECK(at(28, 20)[3] == 0);
    CHECK(at(19, 20)[3] == 0);
    CHECK(at(20, 24)[3] == 0);
    std::array<uint8_t, 256> t{};
    hs.darken(10, 10, 1, 1, t);
    CHECK(at(20, 20)[0] == 75);
    CHECK(at(20, 20)[3] == 128);
    hs.pixel(11, 10, 7);
    CHECK(at(22, 20)[3] == 0);
    CHECK(at(24, 20)[3] == 128);
    fb.fill_rect(0, 0, 640, 400, 1);
    CHECK(at(24, 20)[3] == 0);
    // half off the left edge, and cleared with the layer
    hs.sprite(s, 0, -2, 0);
    CHECK(at(0, 0)[3] == 128);
    CHECK(at(4, 0)[3] == 0);
    fb.clear_layer();
    CHECK(at(0, 0)[3] == 0);
    fb.art = nullptr;
    fb.clear_layer();
    CHECK(fb.plane() == nullptr);
}

TEST_CASE("ui art: the originals as replacements of themselves look the same") {
    auto dir = scr::find_game_dir();
    if (!dir) SKIP("original game data not present");
    const auto path = scr::resolve_game_file(*dir, "GFX/GAME.DAT");
    REQUIRE(path.has_value());
    scr::Hud hud;
    REQUIRE(hud.load(*path, true));
    scr::Palette pal;
    for (size_t i = 0; i < 256; ++i) pal[i] = {uint8_t(i), uint8_t(255 - i), uint8_t(i * 7)};
    TempDir tmp("screamer_test_ui_same");
    const auto file = [&](uint64_t key) { return tmp.path / "ui" / ("x_" + scr::hash_name(key) + ".png"); };
    save_png(scr::ui_overlay_rgba(hud.labels, 640, 400, pal), file(scr::ui_picture_key("IMPLET")));
    save_png(scr::ui_overlay_rgba(hud.gauges, 640, 400, pal), file(scr::ui_picture_key("IMPRES")));
    for (int i = 0; i < int(hud.sprites.sprites.size()); ++i)
        save_png(scr::ui_sprite_rgba(hud.sprites, i, pal), file(scr::ui_sprite_key(scr::UiSheet::GameSprites, i)));
    for (const scr::UiFontUse& u : scr::ui_font_uses())
        if (u.sheet == scr::UiSheet::GameFont)
            for (int c = hud.fonts.fonts[size_t(u.font)].first; c < hud.fonts.fonts[size_t(u.font)].first + hud.fonts.fonts[size_t(u.font)].count; ++c) {
                const scr::RgbaImage g = scr::ui_glyph_rgba(hud.fonts, u.font, c, u.mode, pal);
                if (g.width > 0) save_png(g, file(scr::ui_glyph_key(u.sheet, u.font, c, u.mode)));
            }
    const auto art = scr::UiArt::make(std::make_shared<const scr::TexturePack>(scr::TexturePack::scan(tmp.path.string())));
    REQUIRE(art != nullptr);
    std::array<uint8_t, 256> identity{};
    for (int i = 0; i < 256; ++i) identity[size_t(i)] = uint8_t(i);
    scr::HudState st;
    st.time_left = 15;
    st.countdown_stage = 0;
    for (const bool wide : {false, true}) {
        const int w = wide ? 1422 : 1280, h = 800;
        scr::Framebuffer a(w, h), b(w, h);
        for (scr::Framebuffer* f : {&a, &b}) {
            f->wide = wide;
            f->palette() = pal;
            f->set_layered(true);
        }
        b.art = art;
        a.clear_layer();
        b.clear_layer();
        scr::Hud ha = hud, hb = hud;
        a.set_layered(false);  // (drawn straight into the picture, not HudPictures)
        ha.draw(a, st, identity, 0.02f, 49);
        hb.draw(b, st, identity, 0.02f, 49);
        REQUIRE(b.plane() != nullptr);
        int differing = 0, replaced = 0;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const uint8_t* p = b.plane() + (size_t(y) * size_t(w) + size_t(x)) * 4;
                const scr::Rgb under = b.cover()[size_t(y) * size_t(w) + size_t(x)] == scr::Framebuffer::kCovered ? pal[b.at(x, y)] : pal[0];
                const scr::Rgb shown = p[3] ? scr::Rgb{p[0], p[1], p[2]} : under;
                replaced += p[3] != 0;
                differing += !(shown == pal[a.at(x, y)]);
            }
        CHECK(replaced > 3000);
        // (wide: 1.67 pixels a HUD pixel, whose edges may round the other way)
        if (wide) CHECK(differing * 10 < replaced);
        else CHECK(differing == 0);
        if (differing) std::printf("  %d of %d replaced pixels differ\n", differing, replaced);
    }
}

TEST_CASE("ui art: the fonts' letters and modes are in the sheets") {
    auto dir = scr::find_game_dir();
    if (!dir) SKIP("original game data not present");
    const auto game = scr::resolve_game_file(*dir, "GFX/GAME.DAT"), graf = scr::resolve_game_file(*dir, "GFX/GRAF.DAT");
    REQUIRE(game.has_value());
    REQUIRE(graf.has_value());
    const auto ga = scr::Archive::open(*game), gr = scr::Archive::open(*graf);
    REQUIRE(ga.has_value());
    REQUIRE(gr.has_value());
    // both sets have the same letters and sprites, so that a file from one serves the other
    for (const auto& [a, name] : {std::pair{&*ga, "GAME"}, std::pair{&*gr, "MENU"}, std::pair{&*gr, "ATTR"}}) {
        const auto l = scr::HudFonts::parse(a->read(std::string(name) + "L.FNT").value());
        const auto h = scr::HudFonts::parse(a->read(std::string(name) + "H.FNT").value());
        REQUIRE(l.has_value());
        REQUIRE(h.has_value());
        REQUIRE(l->fonts.size() == h->fonts.size());
        for (size_t i = 0; i < l->fonts.size(); ++i) {
            CHECK(l->fonts[i].first == h->fonts[i].first);
            CHECK(l->fonts[i].count == h->fonts[i].count);
        }
        for (const scr::UiFontUse& u : scr::ui_font_uses())
            if (std::string(scr::ui_sheet_name(u.sheet)) == name) CHECK(size_t(u.font) < h->fonts.size());
    }
    for (const std::string& n : scr::ui_backdrop_names()) {
        CHECK(gr->find(n + "L.PCX") != nullptr);
        CHECK(gr->find(n + "H.PCX") != nullptr);
    }
    for (const std::string& n : scr::ui_overlay_names())
        CHECK(ga->find(n + "H.PKC") != nullptr || ga->find(n + "_H.PKC") != nullptr);
}
