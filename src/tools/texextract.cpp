#include "../debug_report.h"
// texextract: writes every texture of the tracks (the materials of GFX/MAPn?.DAT and their sky
// panoramas) as full-colour PNGs, named so that the hardware renderer takes edited copies as
// replacements (core/texture_pack.h). Each picture is written once, in the first place it is
// found, in this order: the cars, the other objects (smoke, shadows), each track's road and
// scenery, its sky, then textures nothing on the track uses. Then the 2D graphics of GFX/GRAF.DAT
// and GAME.DAT (core/ui_art.h) and the menus' own 3D models (GFX/MENU.DAT).
//
//   OUT/cars/AUTO00/MV_mauto_03_<hash>.png      (the model part and the face using it; animated: one file per picture, _f<first frame showing it>)
//   OUT/cars/AUTO00/MV_mauto_02_paint1_MAP4_<hash>_f0.png   (a track's own picture of it, where it is not the
//                                                first track's: the night track's open headlights; replaces it there only)
//   OUT/objects/SMOKE/...
//   OUT/tracks/MAP1/road/..., scenery/..., sky/..., unused/...  (MAPnL.DAT: tracks/MAP1/low/...)
//   OUT/ui/backdrops/MENU1_<hash>.png           the menus', loading and championship pictures
//   OUT/ui/sprites/MENU/MENU_14_<hash>.png      logos, arrows, bars; GAME: start lights, radar, gears ...
//   OUT/ui/fonts/GAME_font1_mode5/..._049_1_<hash>.png   a letter of a font in one of its colours (mode)
//   OUT/ui/overlays/COCK00A_<hash>.png          the HUD's labels and gauges, the dashboards, the car stereo
//   OUT/ui/models/ALETTER/...                   the blocks the menus' lines are spelled with, the track maps
//   OUT/textures.csv                            every texture, where it is used, its type
//
// Usage: texextract [--data DIR] [--out DIR] [--force]
// OUT defaults to textures_original beside the program: the game reads replacements from
// textures (main.cpp, --textures), so only the files copied there and edited count. Files
// already in OUT are kept (so edits are not lost) unless --force is given.

#include "core/archive.h"
#include "core/gamedata.h"
#include "core/hud.h"
#include "core/image.h"
#include "core/model3d.h"
#include "core/pcx.h"
#include "core/texture_pack.h"
#include "core/track.h"
#include "core/ui_art.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

struct Use {
    std::string folder;  // under OUT
    std::string label;   // file name before the hash
    bool by_texels = false;  // named by ObjectTexture::key (the cars and objects: one file for every track)
};

struct Written {
    std::string file;  // first frame's file, relative to OUT
    std::set<std::string> used_by;
    std::vector<scr::RgbaImage> pictures;  // (Use::by_texels) every frame, to tell another track's from
};

// Another picture, not the same with a few stray texels or slightly other colours, as the cars'
// textures have from track to track: in some frame more than 2% of the texels (and more than 12)
// are clearly different.
bool another_picture(const std::vector<scr::RgbaImage>& a, const std::vector<scr::RgbaImage>& b) {
    if (a.size() != b.size()) return true;
    for (size_t f = 0; f < a.size(); ++f) {
        if (a[f].width != b[f].width || a[f].height != b[f].height) return true;
        size_t differ = 0;
        const size_t texels = a[f].pixels.size() / 4;
        for (size_t i = 0; i < texels; ++i) {
            int most = 0;
            for (size_t c = 0; c < 4; ++c) most = std::max(most, std::abs(int(a[f].pixels[i * 4 + c]) - int(b[f].pixels[i * 4 + c])));
            if (most > 60) ++differ;
        }
        if (differ > std::max<size_t>(12, texels / 50)) return true;
    }
    return false;
}

bool write_png(const scr::RgbaImage& img, const fs::path& path) {
    scr::SurfacePtr s(SDL_CreateSurface(img.width, img.height, SDL_PIXELFORMAT_RGBA32));
    if (!s) return false;
    for (int y = 0; y < img.height; ++y)
        std::memcpy(static_cast<uint8_t*>(s->pixels) + size_t(y) * size_t(s->pitch), img.pixels.data() + size_t(y) * size_t(img.width) * 4,
                    size_t(img.width) * 4);
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    return scr::save_image(s.get(), path.string());
}

const char* type_name(const scr::Material& m) {
    if (scr::texture_has_holes(m)) return "transparent";
    return "textured";
}

} // namespace

int main(int argc, char** argv) {
    install_debug_report(true);
    std::string data, out;
    bool force = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--data" && i + 1 < argc) data = argv[++i];
        else if (a == "--out" && i + 1 < argc) out = argv[++i];
        else if (a == "--force") force = true;
        else {
            std::fprintf(stderr, "usage: texextract [--data DIR] [--out DIR] [--force]\n");
            return 2;
        }
    }
    if (out.empty()) {
        const char* base = SDL_GetBasePath();
        out = std::string(base ? base : "") + "textures_original";
    }
    const auto game = scr::find_game_dir(data);
    if (!game) {
        std::fprintf(stderr, "texextract: game data not found (use --data DIR)\n");
        return 1;
    }
    const fs::path root = fs::path(out);
    std::map<uint64_t, Written> done;
    size_t files = 0, kept = 0, failed = 0;
    std::vector<std::string> csv{"file,hash,frames,width,height,type,used_by"};

    // one picture to OUT/rel, unless it is there already
    const auto save = [&](const scr::RgbaImage& img, const fs::path& rel) {
        const fs::path full = root / rel;
        std::error_code ec;
        if (!force && fs::exists(full, ec)) ++kept;
        else if (write_png(img, full)) ++files;
        else ++failed;
    };
    const auto add_row = [&](const std::string& file, uint64_t h, int frames, int w, int ht, const char* type) {
        char row[512];
        std::snprintf(row, sizeof row, "%s,%s,%d,%d,%d,%s,", file.c_str(), scr::hash_name(h).c_str(), frames, w, ht, type);
        csv.push_back(row);
    };
    scr::Palette race_palette{};  // (the HUD's colours are the same on every track)
    bool have_race_palette = false;

    for (int n = 1; n <= 6; ++n)
        for (const char detail : {'H', 'L'}) {
            const std::string name = "MAP" + std::to_string(n);
            const std::string file = name + detail + ".DAT";
            const auto path = scr::resolve_game_file(*game, "GFX/" + file);
            if (!path) continue;
            auto track = scr::load_track(*path, name);
            auto archive = scr::Archive::open(*path);
            if (!track || !track->materials || !archive) {
                std::fprintf(stderr, "texextract: cannot read %s\n", file.c_str());
                continue;
            }
            if (!have_race_palette) {
                race_palette = track->palette;
                have_race_palette = true;
            }
            const scr::MaterialLibrary& lib = *track->materials;
            const auto& mats = lib.materials();
            const std::string track_dir = "tracks/" + name + (detail == 'L' ? "/low" : "");
            // where each material is used first: the cars, other objects, road, scenery
            std::vector<Use> use(mats.size());
            std::vector<std::set<std::string>> users(mats.size());
            // a car's or object's texture: the model part and face using it first (MV_mauto_03)
            const auto part_label = [&](size_t mi) {
                if (mi >= track->object_textures.size() || track->object_textures[mi].part.empty()) return "m" + std::to_string(mi);
                std::string s = track->object_textures[mi].part;
                for (char& c : s)
                    if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-') c = '_';
                char num[8];
                std::snprintf(num, sizeof num, "_%02d", track->object_textures[mi].face);
                return s + num;
            };
            const auto mark = [&](const scr::Model& m, const std::string& folder, const std::string& who, bool by_texels = false) {
                for (const scr::Part& part : m.parts)
                    for (const scr::Face& f : part.faces) {
                        const scr::Material* mat = lib.find(f.material);
                        if (!mat) continue;
                        const size_t mi = size_t(mat - mats.data());
                        if (use[mi].folder.empty()) use[mi] = {folder, by_texels ? part_label(mi) : name + "_m" + std::to_string(mi), by_texels};
                        users[mi].insert(who);
                    }
            };
            std::vector<std::string> objects;
            for (const auto& e : archive->entries()) {
                const std::string& en = e.name;
                if (en.size() > 4 && SDL_strcasecmp(en.c_str() + en.size() - 4, ".3DX") == 0) objects.push_back(en);
            }
            std::sort(objects.begin(), objects.end(), [](const std::string& a, const std::string& b) {
                const bool ca = SDL_strncasecmp(a.c_str(), "AUTO", 4) == 0, cb = SDL_strncasecmp(b.c_str(), "AUTO", 4) == 0;
                return ca != cb ? ca : a < b;
            });
            for (const std::string& o : objects) {
                auto m = scr::load_object(*path, o);
                if (!m) continue;
                const std::string stem = o.substr(0, o.size() - 4);
                const bool car = SDL_strncasecmp(o.c_str(), "AUTO", 4) == 0;
                mark(*m, (car ? "cars/" : "objects/") + stem, stem, true);
            }
            for (int slot : {0, 1})
                for (const scr::Placement& p : track->placements)
                    if (p.slot == slot && p.object >= 0 && size_t(p.object) < track->objects.size())
                        mark(track->objects[size_t(p.object)], track_dir + (slot == 0 ? "/road" : "/scenery"), name + (slot == 0 ? " road" : " scenery"));
            // the track's objects no placement uses (the game places some itself: animations, obstacles)
            for (const scr::Model& m : track->objects) mark(m, track_dir + "/other", name + " other");
            for (size_t mi = 0; mi < mats.size(); ++mi)
                if (use[mi].folder.empty()) use[mi] = {track_dir + "/unused", name + "_m" + std::to_string(mi)};

            for (size_t mi = 0; mi < mats.size(); ++mi) {
                const scr::Material& m = mats[mi];
                if (!scr::texture_replaceable(m)) continue;
                const uint64_t key = mi < track->object_textures.size() ? track->object_textures[mi].key : 0;
                const bool by_key = use[mi].by_texels && key;
                uint64_t h = by_key ? key : scr::texture_hash(lib, m, track->palette);
                std::vector<scr::RgbaImage> pictures_now;
                if (by_key)
                    for (int f = 0; f < scr::texture_frames(m); ++f) pictures_now.push_back(scr::material_rgba(lib, m, f, track->palette));
                auto it = done.find(h);
                std::string own;  // (this track's own picture: under its colours' hash, which wins over the key)
                if (by_key && it != done.end() && another_picture(it->second.pictures, pictures_now)) {
                    h = scr::texture_hash(lib, m, track->palette);
                    it = done.find(h);
                    own = "_" + name;
                }
                if (it != done.end()) {
                    it->second.used_by.insert(users[mi].begin(), users[mi].end());
                    continue;
                }
                Written w;
                w.used_by = users[mi];
                w.pictures = std::move(pictures_now);
                const int frames = scr::texture_frames(m);
                // one file per picture: frames showing the same pixels (most of the cars' 8) share
                // the file of the first of them; a picture shown in every frame has no _f
                std::set<uint32_t> pictures(m.frame_pixels.begin(), m.frame_pixels.end());
                for (int f = 0; f < frames; ++f) {
                    if (f > 0 && std::find(m.frame_pixels.begin(), m.frame_pixels.begin() + f, m.frame_pixels[size_t(f)]) != m.frame_pixels.begin() + f) continue;
                    // (a car's 8 frames: 0-3 its first paint scheme, 4-7 the second (Pose::animation
                    // 0x8000); a picture only one of them shows is labelled with it)
                    std::string paint;
                    if (frames == 8 && use[mi].folder.rfind("cars/", 0) == 0) {
                        bool first = false, second = false;
                        for (int g = 0; g < frames; ++g)
                            if (m.frame_pixels[size_t(g)] == m.frame_pixels[size_t(f)]) (g < 4 ? first : second) = true;
                        if (first != second) paint = first ? "_paint1" : "_paint2";
                    }
                    const std::string fname = use[mi].label + paint + own + "_" + scr::hash_name(h) + (pictures.size() > 1 ? "_f" + std::to_string(f) : "") + ".png";
                    const fs::path rel = fs::path(use[mi].folder) / fs::path(fname);
                    if (f == 0) w.file = rel.generic_string();
                    const fs::path full = root / rel;
                    std::error_code ec;
                    if (!force && fs::exists(full, ec)) {
                        ++kept;
                        continue;
                    }
                    if (write_png(scr::material_rgba(lib, m, f, track->palette), full)) ++files;
                    else ++failed;
                }
                char row[512];
                std::snprintf(row, sizeof row, "%s,%s,%d,%d,%d,%s,", w.file.c_str(), scr::hash_name(h).c_str(), frames, m.width, m.height, type_name(m));
                csv.push_back(row);
                done.emplace(h, std::move(w));
            }
            if (track->background) {
                const uint64_t h = scr::texture_hash(*track->background, track->palette);
                if (!done.count(h)) {
                    const fs::path rel = fs::path(track_dir + "/sky") / fs::path(name + "_sky_" + scr::hash_name(h) + ".png");
                    const fs::path full = root / rel;
                    std::error_code ec;
                    if (!force && fs::exists(full, ec)) ++kept;
                    else if (write_png(scr::panorama_rgba(*track->background, track->palette), full)) ++files;
                    else ++failed;
                    char row[512];
                    std::snprintf(row, sizeof row, "%s,%s,1,%d,%d,sky,", rel.generic_string().c_str(), scr::hash_name(h).c_str(),
                                  track->background->width, track->background->height);
                    csv.push_back(row);
                    Written w;
                    w.file = rel.generic_string();
                    w.used_by.insert(name + " sky");
                    done.emplace(h, std::move(w));
                }
            }
            std::printf("%s: %zu materials\n", file.c_str(), mats.size());
        }

    // The 2D graphics, from the 640x400 set (STARTH.EXE's) where there is one. They are named by
    // what they are (core/ui_art.h), so a file made from one set serves both.
    const auto open_gfx = [&](const char* name) {
        const auto path = scr::resolve_game_file(*game, std::string("GFX/") + name);
        auto a = path ? scr::Archive::open(*path) : std::nullopt;
        if (!a) std::fprintf(stderr, "texextract: cannot read %s\n", name);
        return a;
    };
    const auto read_set = [](const scr::Archive& a, const std::string& stem, const char* ext, bool& high) {
        auto d = a.read(stem + "H" + ext);
        high = d.has_value();
        return d ? d : a.read(stem + "L" + ext);
    };
    const size_t before_ui = done.size();
    const auto add_ui = [&](const std::string& folder, const std::string& label, uint64_t key, const scr::RgbaImage& img, const char* type, const std::string& who) {
        if (img.width <= 0 || img.height <= 0 || done.count(key)) return;
        bool any = false;  // (a letter the font does not have: nothing)
        for (size_t i = 3; i < img.pixels.size() && !any; i += 4) any = img.pixels[i] != 0;
        if (!any) return;
        const std::string rel = "ui/" + folder + "/" + label + "_" + scr::hash_name(key) + ".png";
        save(img, fs::path(rel));
        add_row(rel, key, 1, img.width, img.height, type);
        done.emplace(key, Written{rel, {who}});
    };
    const auto add_sprites = [&](const scr::Archive& a, scr::UiSheet sheet, const auto& palette_of) {
        const std::string name = scr::ui_sheet_name(sheet);
        bool high = false;
        const auto bytes = read_set(a, name, ".SPR", high);
        const auto s = bytes ? scr::HudSprites::parse(*bytes) : std::nullopt;
        if (!s) return;
        for (int i = 0; i < int(s->sprites.size()); ++i) {
            char label[32];
            std::snprintf(label, sizeof label, "%s_%02d", name.c_str(), i);
            add_ui("sprites/" + name, label, scr::ui_sprite_key(sheet, i), scr::ui_sprite_rgba(*s, i, palette_of(i)), "sprite", name + ".SPR");
        }
    };
    const auto add_font = [&](const scr::Archive& a, scr::UiSheet sheet, const auto& palette_of) {
        const std::string name = scr::ui_sheet_name(sheet);
        bool high = false;
        const auto bytes = read_set(a, name, ".FNT", high);
        const auto f = bytes ? scr::HudFonts::parse(*bytes) : std::nullopt;
        if (!f) return;
        for (const scr::UiFontUse& u : scr::ui_font_uses()) {
            if (u.sheet != sheet || size_t(u.font) >= f->fonts.size()) continue;
            const std::string font = name + "_font" + std::to_string(u.font) + "_mode" + std::to_string(u.mode);
            const scr::HudFont& fn = f->fonts[size_t(u.font)];
            for (int c = fn.first; c < fn.first + fn.count; ++c) {
                char label[64];
                // (the letter's code, then the letter where a file name can have it)
                if (std::isalnum(static_cast<unsigned char>(c))) std::snprintf(label, sizeof label, "%s_%03d_%c", font.c_str(), c, c);
                else std::snprintf(label, sizeof label, "%s_%03d", font.c_str(), c);
                add_ui("fonts/" + font, label, scr::ui_glyph_key(sheet, u.font, c, u.mode), scr::ui_glyph_rgba(*f, u.font, c, u.mode, palette_of(u.mode)),
                       "letter", u.what);
            }
        }
    };
    std::map<std::string, scr::Palette> pcx_palettes;
    if (const auto a = open_gfx("GRAF.DAT")) {
        for (const std::string& name : scr::ui_backdrop_names()) {
            bool high = false;
            const auto bytes = read_set(*a, name, ".PCX", high);
            const auto img = bytes ? scr::decode_pcx(*bytes) : std::nullopt;
            if (!img) continue;
            pcx_palettes[name] = img->palette();
            add_ui("backdrops", name, scr::ui_picture_key(name), scr::panorama_rgba(*img, img->palette()), "backdrop", name + ".PCX");
        }
        // (the menus' letters are drawn in the colours of the backdrop behind them: the same on every
        // page that uses the mode, but for the last championship pages)
        add_font(*a, scr::UiSheet::MenuFont, [&](int mode) -> const scr::Palette& { return pcx_palettes[mode < 2 ? "LOAD1" : "MENU1"]; });
        // (the sprites too; the big logo is only on the main menu)
        add_sprites(*a, scr::UiSheet::MenuSprites, [&](int) -> const scr::Palette& { return pcx_palettes["MENU1"]; });
        if (have_race_palette) {
            add_font(*a, scr::UiSheet::AttrFont, [&](int) -> const scr::Palette& { return race_palette; });
            add_sprites(*a, scr::UiSheet::LogoSprites, [&](int) -> const scr::Palette& { return race_palette; });
        }
    }
    if (const auto a = have_race_palette ? open_gfx("GAME.DAT") : std::nullopt) {
        add_font(*a, scr::UiSheet::GameFont, [&](int) -> const scr::Palette& { return race_palette; });
        add_sprites(*a, scr::UiSheet::GameSprites, [&](int) -> const scr::Palette& { return race_palette; });
        for (const std::string& name : scr::ui_overlay_names()) {
            bool high = false;
            auto bytes = read_set(*a, name, ".PKC", high);
            if (!bytes) bytes = read_set(*a, name + "_", ".PKC", high);
            if (!bytes) continue;
            const int k = high ? 2 : 1;
            add_ui("overlays", name, scr::ui_picture_key(name), scr::ui_overlay_rgba(*bytes, 320 * k, 200 * k, race_palette), "overlay", name + ".PKC");
        }
    }
    // The menus' 3D models with textures of their own: the letters' blocks and the track maps (the
    // cars are the tracks' ones).
    if (const auto a = open_gfx("MENU.DAT")) {
        auto mlb = a->read("MENU.MLB");
        const auto lib = mlb ? scr::MaterialLibrary::parse(std::move(*mlb)) : std::nullopt;
        if (lib) {
            const auto textures = scr::object_textures(*a, *lib);
            for (size_t mi = 0; mi < textures.size(); ++mi) {
                const scr::Material& m = lib->materials()[mi];
                const scr::ObjectTexture& t = textures[mi];
                if (!t.key || !scr::texture_replaceable(m) || done.count(t.key)) continue;
                const scr::Palette& pal = pcx_palettes[t.object.rfind("AMAP", 0) == 0 ? "MENU3" : "MENU1"];
                std::string label = t.part.empty() ? t.object : t.part;
                for (char& c : label)
                    if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-') c = '_';
                char num[16];
                std::snprintf(num, sizeof num, "_%02d", t.face);
                label += num;
                const int frames = scr::texture_frames(m);
                const bool one = std::set<uint32_t>(m.frame_pixels.begin(), m.frame_pixels.end()).size() <= 1;
                std::string first;
                for (int f = 0; f < frames; ++f) {
                    if (f > 0 && std::find(m.frame_pixels.begin(), m.frame_pixels.begin() + f, m.frame_pixels[size_t(f)]) != m.frame_pixels.begin() + f) continue;
                    const std::string rel = "ui/models/" + t.object + "/" + label + "_" + scr::hash_name(t.key) + (one ? "" : "_f" + std::to_string(f)) + ".png";
                    if (first.empty()) first = rel;
                    save(scr::material_rgba(*lib, m, f, pal), fs::path(rel));
                }
                add_row(first, t.key, frames, m.width, m.height, type_name(m));
                done.emplace(t.key, Written{first, {t.object}});
            }
        }
    }
    std::printf("menus and HUD: %zu graphics\n", done.size() - before_ui);

    // the CSV, with every user of each texture
    {
        std::error_code ec;
        fs::create_directories(root, ec);
        std::ofstream f(root / "textures.csv", std::ios::binary);
        f << csv[0] << "\r\n";
        for (size_t i = 1; i < csv.size(); ++i) {
            std::string row = csv[i];
            const std::string hash = row.substr(row.find(',') + 1, 12);
            uint64_t h = 0;
            for (char c : hash) h = (h << 4) | uint64_t(c <= '9' ? c - '0' : c - 'a' + 10);
            std::string who;
            for (const std::string& u : done[h].used_by) who += (who.empty() ? "" : " ") + u;
            f << row << '"' << who << '"' << "\r\n";
        }
    }
    std::printf("%zu textures: %zu files written, %zu kept, %zu failed, in %s\n", done.size(), files, kept, failed, root.string().c_str());
    return failed ? 1 : 0;
}
