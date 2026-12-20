#pragma once
// Replacement 2D graphics (ours): full-colour PNGs in place of the menus' backdrops, the logos,
// sprites and letters and the race's HUD and dashboards, drawn by the hardware renderer.
//
// They come from the same folder as the replacement textures and are named the same way
// (core/texture_pack.h: a name ending in _<12 hex digits>.png), but the number stands for which
// graphic it is, not for its colours: the entry's name without the L or H of its set (320x200 or
// 640x400), and for a sheet the sprite, or the letter's font, code and mode. So one file serves
// both sets. Letters are drawn in colour (4-bit pixel | mode << 4), so each mode the game uses a
// font in has its own files (ui_font_uses).
//
// A replacement may be of any size: it fills the place of the original's rectangle on the
// picture, at the picture's resolution, with smooth edges where its alpha has them
// (Framebuffer::plane). One no larger than the 640x400 original keeps hard pixels, as that has.

#include "core/framebuffer.h"
#include "core/texture_pack.h"

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace scr {

class HudFonts;
class HudSprites;
struct PcxImage;

// The sheets (.FNT and .SPR) a HudFonts or HudSprites can be.
enum class UiSheet : uint8_t { None, MenuFont, GameFont, AttrFont, MenuSprites, GameSprites, LogoSprites };
const char* ui_sheet_name(UiSheet s);  // "MENU", "GAME", "ATTR", "LOGO"

// An archive entry's name without its extension and its set's letter: "menu1l.pcx" -> "MENU1",
// "IMPLET_H.PKC" -> "IMPLET".
std::string ui_base_name(std::string_view entry);

// The numbers in the files' names. picture: a whole-screen graphic (.PCX or .PKC) by its ui_base_name.
uint64_t ui_picture_key(std::string_view base_name);
uint64_t ui_sprite_key(UiSheet sheet, int index);
uint64_t ui_glyph_key(UiSheet sheet, int font, int ch, int mode);

// The modes the game draws each font in.
struct UiFontUse {
    UiSheet sheet;
    int font, mode;
    const char* what;
};
const std::vector<UiFontUse>& ui_font_uses();
// The whole-screen graphics (ui_base_name): the .PCX of GRAF.DAT, the .PKC of GAME.DAT.
const std::vector<std::string>& ui_backdrop_names();
const std::vector<std::string>& ui_overlay_names();

// The originals in full colour (texextract); alpha 0 where nothing is drawn.
RgbaImage ui_sprite_rgba(const HudSprites& s, int index, const Palette& pal);
RgbaImage ui_glyph_rgba(const HudFonts& f, int font, int ch, int mode, const Palette& pal);
RgbaImage ui_overlay_rgba(const std::vector<uint8_t>& pkc, int w, int h, const Palette& pal);

// An image at w x h pixels, its colours times its alpha (premultiplied).
struct UiPicture {
    int w = 0, h = 0;
    std::vector<uint8_t> px;  // w * h * 4
    // per row, in cells of `cell` pixels: kEmpty nothing to draw, kSolid opaque, kMixed
    enum Cell : uint8_t { kEmpty, kSolid, kMixed };
    int cell = 1, cells = 0;
    std::vector<uint8_t> kind;  // cells * h
};
// hard: each pixel as it is (scaling up), its edges rounded as HudSurface does (middle: as the
// graphics card does, for the backdrops); otherwise smoothed, up or down.
UiPicture ui_scale(const RgbaImage& img, int w, int h, bool hard, bool middle = false);
// Whether an image standing in for w x h pixels of a set (scale 1: 320x200, 2: 640x400) is no larger
// than the 640x400 original.
bool ui_original_size(const RgbaImage& img, int w, int h, int scale);
// A backdrop's replacement at w x h, opaque (over the original where it is see-through): RGBA.
std::vector<uint8_t> ui_backdrop(const RgbaImage& img, const PcxImage& original, int w, int h);

class UiArt {
public:
    // The pack's 2D replacements; null when it has none.
    static std::shared_ptr<UiArt> make(std::shared_ptr<const TexturePack> pack);
    // Some of the race's HUD is replaced.
    bool in_race() const { return race_; }
    size_t size() const { return count_; }
    uint64_t sprite(UiSheet sheet, int index) const;  // the key, 0: not replaced
    uint64_t glyph(UiSheet sheet, int font, int ch, int mode) const;
    uint64_t picture(uint64_t key) const { return key && pack_->has(key) ? key : 0; }
    // The replacement as it is in the file (null: it cannot be read).
    const RgbaImage* image(uint64_t key);
    // ... at w x h pixels, in place of ow x oh pixels of the set of that scale. Kept for the next
    // picture; the pointer is good until the next call.
    const UiPicture* scaled(uint64_t key, int w, int h, int ow, int oh, int scale, bool flip);

private:
    void trim(size_t more);
    std::shared_ptr<const TexturePack> pack_;
    bool race_ = false;
    size_t count_ = 0;
    std::unordered_map<uint32_t, uint64_t> found_;  // sheet, font, mode, letter or sprite -> key
    std::map<uint64_t, RgbaImage> images_;          // (empty: it cannot be read)
    std::map<std::tuple<uint64_t, int, int, bool>, UiPicture> scaled_;
    size_t bytes_ = 0;
};

} // namespace scr
