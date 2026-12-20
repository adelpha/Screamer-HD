#include "core/ui_art.h"

#include "core/hud.h"
#include "core/pcx.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>

namespace scr {
namespace {

uint64_t name_key(const std::string& s) {
    // FNV-1a, folded to the 48 bits of the file names (as the textures' hashes)
    uint64_t h = 0xcbf29ce484222325ull;
    for (const char c : s) h = (h ^ uint8_t(c)) * 0x100000001b3ull;
    return ((h ^ (h >> 48)) & 0xffffffffffffull) | 1;  // (never 0)
}

uint32_t packed(UiSheet sheet, int font, int ch, int mode) {
    return uint32_t(sheet) << 24 | uint32_t(font & 0xff) << 16 | uint32_t(mode & 0xff) << 8 | uint32_t(ch & 0xff);
}

// the letters, fonts and sprites looked for (the sheets have no more)
constexpr int kFonts = 8, kFirstChar = 32, kLastChar = 127, kSprites = 128;

// one direction of ui_scale: for each output pixel its source pixels and their weights
struct Taps {
    std::vector<int> first;
    std::vector<float> weight;  // n of them for each
    int n = 0;
    Taps(int from, int to, bool hard, bool middle) {
        const double step = double(from) / to;
        const double reach = std::max(1.0, step);  // (a triangle: linear between pixels up, an average down)
        n = hard ? 1 : int(std::ceil(reach * 2)) + 1;
        first.resize(size_t(to));
        weight.assign(size_t(to) * size_t(n), 0.0f);
        for (int i = 0; i < to; ++i) {
            const double at = (i + 0.5) * step;
            if (hard) {
                // (the source pixel at this one's middle, or as HudSurface::pixel has them: s starts at int(s * to / from))
                const int s = middle ? int(at) : int((int64_t(i + 1) * from + to - 1) / to) - 1;
                first[size_t(i)] = std::clamp(s, 0, from - 1);
                weight[size_t(i)] = 1.0f;
                continue;
            }
            const int a = int(std::floor(at - reach));
            first[size_t(i)] = a;
            double sum = 0;
            for (int k = 0; k < n; ++k) sum += std::max(0.0, 1.0 - std::fabs(a + k + 0.5 - at) / reach);
            for (int k = 0; k < n; ++k)
                weight[size_t(i) * size_t(n) + size_t(k)] = float(std::max(0.0, 1.0 - std::fabs(a + k + 0.5 - at) / reach) / sum);
        }
    }
};

} // namespace

const char* ui_sheet_name(UiSheet s) {
    switch (s) {
    case UiSheet::MenuFont:
    case UiSheet::MenuSprites: return "MENU";
    case UiSheet::GameFont:
    case UiSheet::GameSprites: return "GAME";
    case UiSheet::AttrFont: return "ATTR";
    case UiSheet::LogoSprites: return "LOGO";
    default: return "";
    }
}

std::string ui_base_name(std::string_view entry) {
    std::string s(entry.substr(0, entry.find('.')));
    for (char& c : s) c = char(std::toupper(static_cast<unsigned char>(c)));
    if (!s.empty() && (s.back() == 'L' || s.back() == 'H')) s.pop_back();
    if (!s.empty() && s.back() == '_') s.pop_back();
    return s;
}

uint64_t ui_picture_key(std::string_view base_name) { return name_key("ui/picture/" + std::string(base_name)); }

uint64_t ui_sprite_key(UiSheet sheet, int index) {
    return name_key(std::string("ui/sprite/") + ui_sheet_name(sheet) + "/" + std::to_string(index));
}

uint64_t ui_glyph_key(UiSheet sheet, int font, int ch, int mode) {
    return name_key(std::string("ui/font/") + ui_sheet_name(sheet) + "/" + std::to_string(font) + "/" + std::to_string(mode) + "/" +
                    std::to_string(ch));
}

const std::vector<UiFontUse>& ui_font_uses() {
    // every text() of core/menu.cpp, core/hud.cpp, core/attract.cpp and main.cpp
    static const std::vector<UiFontUse> k{
        {UiSheet::MenuFont, 0, 0, "records headings"},
        {UiSheet::MenuFont, 0, 2, "car select; notices; press a key"},
        {UiSheet::MenuFont, 0, 15, "championship standings"},
        {UiSheet::MenuFont, 1, 0, "records; loading screen's small text"},
        {UiSheet::MenuFont, 1, 1, "records: the selected line"},
        {UiSheet::MenuFont, 1, 2, "car figures and paint; NEW TRACK"},
        {UiSheet::MenuFont, 2, 2, "track names; name entry; championship text"},
        {UiSheet::MenuFont, 3, 0, "LOADING; records title"},
        {UiSheet::MenuFont, 3, 2, "page titles; championship text"},
        {UiSheet::GameFont, 0, 2, "race result; PLAY AGAIN? and its selected answer"},
        {UiSheet::GameFont, 0, 14, "PLAY AGAIN?: the answers"},
        {UiSheet::GameFont, 1, 0, "the F9 and F10 notes"},
        {UiSheet::GameFont, 1, 5, "lap and position"},
        {UiSheet::GameFont, 2, 1, "gear"},
        {UiSheet::GameFont, 2, 7, "speed"},
        {UiSheet::GameFont, 3, 2, "lap times"},
        {UiSheet::GameFont, 4, 5, "number of laps"},
        {UiSheet::GameFont, 5, 3, "car stereo: the volume's name"},
        {UiSheet::GameFont, 5, 9, "car stereo: the CD's tracks"},
        {UiSheet::GameFont, 6, 2, "time left"},
        {UiSheet::AttrFont, 0, 2, "credits"},
    };
    return k;
}

const std::vector<std::string>& ui_backdrop_names() {
    static const std::vector<std::string> k{"MENU1",  "MENU2",  "MENU3",  "MENU4",  "LOAD1",  "LOAD2",  "LOAD3",  "LOAD4",
                                            "LOAD5",  "LOAD6",  "CHAMP0", "CHAMP1", "CHAMP2", "CHAMP3", "CHAMP4", "CHAMP5",
                                            "CHAMP6", "CHAMP7", "NET"};
    return k;
}

const std::vector<std::string>& ui_overlay_names() {
    static const std::vector<std::string> k = [] {
        std::vector<std::string> v{"IMPLET", "IMPRES", "CDFRONT"};
        for (int i = 0; i < 7; ++i)
            for (const char* ab : {"A", "B"}) v.push_back("COCK0" + std::to_string(i) + ab);
        return v;
    }();
    return k;
}

RgbaImage ui_sprite_rgba(const HudSprites& s, int index, const Palette& pal) {
    RgbaImage img;
    if (index < 0 || size_t(index) >= s.sprites.size()) return img;
    const HudSprite& sp = s.sprites[size_t(index)];
    img.width = std::max(0, sp.w);
    img.height = std::max(0, sp.h);
    img.pixels.assign(size_t(img.width) * size_t(img.height) * 4, 0);
    for (size_t i = 0; i < size_t(img.width) * size_t(img.height) && sp.offset + i < s.data.size(); ++i) {
        const uint8_t c = s.data[sp.offset + i];
        if (!c) continue;
        const uint8_t px[4] = {pal[c].r, pal[c].g, pal[c].b, 255};
        std::memcpy(&img.pixels[i * 4], px, 4);
    }
    return img;
}

RgbaImage ui_glyph_rgba(const HudFonts& f, int font, int ch, int mode, const Palette& pal) {
    RgbaImage img;
    if (font < 0 || size_t(font) >= f.fonts.size()) return img;
    const HudFont& fn = f.fonts[size_t(font)];
    if (ch < fn.first || ch >= fn.first + fn.count) return img;
    const auto& g = fn.glyphs[size_t(ch - fn.first)];
    img.width = std::max(0, g[0]);
    img.height = std::max(0, fn.height);
    img.pixels.assign(size_t(img.width) * size_t(img.height) * 4, 0);
    const size_t row_bytes = size_t(img.width + 1) / 2;
    for (int y = 0; y < img.height; ++y)
        for (int x = 0; x < img.width; ++x) {
            const size_t o = size_t(g[1]) + size_t(y) * row_bytes + size_t(x / 2);
            const int v = o >= f.data.size() ? 0 : (x & 1) == 0 ? f.data[o] >> 4 : f.data[o] & 0xf;
            if (!v) continue;
            const Rgb& c = pal[size_t(v | mode << 4) & 0xff];
            const uint8_t px[4] = {c.r, c.g, c.b, 255};
            std::memcpy(&img.pixels[(size_t(y) * size_t(img.width) + size_t(x)) * 4], px, 4);
        }
    return img;
}

RgbaImage ui_overlay_rgba(const std::vector<uint8_t>& p, int w, int h, const Palette& pal) {
    // (HudSurface::rle)
    RgbaImage img;
    img.width = w;
    img.height = h;
    const size_t total = size_t(w) * size_t(h);
    img.pixels.assign(total * 4, 0);
    size_t i = 0, pos = 0;
    while (i + 4 <= p.size()) {
        int32_t n = 0;
        std::memcpy(&n, p.data() + i, 4);
        i += 4;
        if (n == 0) break;
        if (n < 0) {
            pos += size_t(-int64_t(n));
            continue;
        }
        for (int32_t k = 0; k < n && i < p.size(); ++k, ++i, ++pos) {
            if (pos >= total) continue;
            const Rgb& c = pal[p[i]];
            const uint8_t px[4] = {c.r, c.g, c.b, 255};
            std::memcpy(&img.pixels[pos * 4], px, 4);
        }
    }
    return img;
}

bool ui_original_size(const RgbaImage& img, int w, int h, int scale) {
    // (the two sets' sprites differ by a pixel or two from twice the size)
    const int k = scale > 1 ? 1 : 2;
    return img.width <= w * k + 2 && img.height <= h * k + 2;
}

UiPicture ui_scale(const RgbaImage& img, int w, int h, bool hard, bool middle) {
    UiPicture out;
    if (img.width <= 0 || img.height <= 0 || w <= 0 || h <= 0) return out;
    out.w = w;
    out.h = h;
    out.px.resize(size_t(w) * size_t(h) * 4);
    const Taps tx(img.width, w, hard && w >= img.width, middle), ty(img.height, h, hard && h >= img.height, middle);
    // along the rows (colours times alpha), each source row when it is first needed; then down
    std::vector<std::vector<float>> rows(size_t(img.height));
    const size_t n4 = size_t(w) * 4;
    const auto row = [&](int y) -> const std::vector<float>& {
        std::vector<float>& r = rows[size_t(y)];
        if (!r.empty()) return r;
        r.assign(n4, 0.0f);
        const uint8_t* const src = img.pixels.data() + size_t(y) * size_t(img.width) * 4;
        for (int x = 0; x < w; ++x)
            for (int k = 0; k < tx.n; ++k) {
                const float wt = tx.weight[size_t(x) * size_t(tx.n) + size_t(k)];
                if (wt <= 0) continue;
                const uint8_t* p = src + size_t(std::clamp(tx.first[size_t(x)] + k, 0, img.width - 1)) * 4;
                const float a = p[3] * wt;
                float* o = &r[size_t(x) * 4];
                o[0] += p[0] * a / 255.0f;
                o[1] += p[1] * a / 255.0f;
                o[2] += p[2] * a / 255.0f;
                o[3] += a;
            }
        return r;
    };
    std::vector<float> sum(n4);
    for (int y = 0; y < h; ++y) {
        std::fill(sum.begin(), sum.end(), 0.0f);
        for (int k = 0; k < ty.n; ++k) {
            const float wt = ty.weight[size_t(y) * size_t(ty.n) + size_t(k)];
            if (wt <= 0) continue;
            const std::vector<float>& r = row(std::clamp(ty.first[size_t(y)] + k, 0, img.height - 1));
            for (size_t i = 0; i < n4; ++i) sum[i] += r[i] * wt;
        }
        uint8_t* o = out.px.data() + size_t(y) * n4;
        for (size_t i = 0; i < n4; ++i) o[i] = uint8_t(std::min(255.0f, sum[i] + 0.5f));
        // (the rows above are not needed again)
        const int done = std::min(ty.first[size_t(y)], img.height);
        for (int k = done - 1; k >= 0 && !rows[size_t(k)].empty(); --k) std::vector<float>().swap(rows[size_t(k)]);
    }
    out.cell = std::max(1, (w + 63) / 64);
    out.cells = (w + out.cell - 1) / out.cell;
    out.kind.resize(size_t(out.cells) * size_t(h));
    for (int y = 0; y < h; ++y)
        for (int c = 0; c < out.cells; ++c) {
            bool any = false, all = true;
            for (int x = c * out.cell; x < std::min(w, (c + 1) * out.cell); ++x) {
                const uint8_t a = out.px[(size_t(y) * size_t(w) + size_t(x)) * 4 + 3];
                any = any || a > 0;
                all = all && a == 255;
            }
            out.kind[size_t(y) * size_t(out.cells) + size_t(c)] = all ? UiPicture::kSolid : any ? UiPicture::kMixed : UiPicture::kEmpty;
        }
    return out;
}

std::vector<uint8_t> ui_backdrop(const RgbaImage& img, const PcxImage& original, int w, int h) {
    UiPicture p = ui_scale(img, w, h, ui_original_size(img, 640, 400, 2), true);
    std::vector<uint8_t> out = std::move(p.px);
    out.resize(size_t(w) * size_t(h) * 4);
    const Palette pal = original.palette();
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            uint8_t* o = &out[(size_t(y) * size_t(w) + size_t(x)) * 4];
            if (o[3] == 255) continue;
            const size_t at = size_t(int64_t(y) * original.height / h) * size_t(original.width) + size_t(int64_t(x) * original.width / w);
            const Rgb& c = pal[original.pixels[at]];
            const int b = 255 - o[3];
            o[0] = uint8_t(std::min(255, o[0] + (c.r * b + 127) / 255));
            o[1] = uint8_t(std::min(255, o[1] + (c.g * b + 127) / 255));
            o[2] = uint8_t(std::min(255, o[2] + (c.b * b + 127) / 255));
            o[3] = 255;
        }
    return out;
}

std::shared_ptr<UiArt> UiArt::make(std::shared_ptr<const TexturePack> pack) {
    if (!pack || pack->empty()) return nullptr;
    auto a = std::make_shared<UiArt>();
    const auto look = [&](uint32_t at, uint64_t key, bool race) {
        if (!pack->has(key)) return;
        if (at) a->found_.emplace(at, key);
        ++a->count_;
        a->race_ = a->race_ || race;
    };
    for (const std::string& n : ui_backdrop_names()) look(0, ui_picture_key(n), false);
    for (const std::string& n : ui_overlay_names()) look(0, ui_picture_key(n), n != "CDFRONT");
    for (const UiSheet s : {UiSheet::MenuSprites, UiSheet::GameSprites, UiSheet::LogoSprites})
        for (int i = 0; i < kSprites; ++i) look(packed(s, 0, i, 0), ui_sprite_key(s, i), s == UiSheet::GameSprites);
    for (const UiSheet s : {UiSheet::MenuFont, UiSheet::GameFont, UiSheet::AttrFont})
        for (int f = 0; f < kFonts; ++f)
            for (int m = 0; m < 16; ++m)
                for (int c = kFirstChar; c <= kLastChar; ++c) look(packed(s, f, c, m), ui_glyph_key(s, f, c, m), s == UiSheet::GameFont);
    if (!a->count_) return nullptr;
    a->pack_ = std::move(pack);
    return a;
}

uint64_t UiArt::sprite(UiSheet sheet, int index) const {
    if (index < 0 || index >= kSprites) return 0;
    const auto it = found_.find(packed(sheet, 0, index, 0));
    return it == found_.end() ? 0 : it->second;
}

uint64_t UiArt::glyph(UiSheet sheet, int font, int ch, int mode) const {
    const auto it = found_.find(packed(sheet, font, ch, mode));
    return it == found_.end() ? 0 : it->second;
}

void UiArt::trim(size_t more) {
    // (a 4K backdrop is 33 MB; what the pages before needed goes)
    constexpr size_t kMost = size_t(384) << 20;
    bytes_ += more;
    if (bytes_ <= kMost) return;
    images_.clear();
    scaled_.clear();
    bytes_ = more;
}

const RgbaImage* UiArt::image(uint64_t key) {
    auto it = images_.find(key);
    if (it == images_.end()) {
        auto img = pack_->load(key);  // (says so in the log when it cannot be read)
        if (!img || img->width <= 0 || img->height <= 0) img = RgbaImage{};
        trim(img->pixels.size());
        it = images_.emplace(key, std::move(*img)).first;
    }
    return it->second.pixels.empty() ? nullptr : &it->second;
}

const UiPicture* UiArt::scaled(uint64_t key, int w, int h, int ow, int oh, int scale, bool flip) {
    const std::tuple<uint64_t, int, int, bool> at{key, w, h, flip};
    if (const auto it = scaled_.find(at); it != scaled_.end()) return &it->second;
    const RgbaImage* img = image(key);
    if (!img) return nullptr;
    const bool hard = ui_original_size(*img, ow, oh, scale);
    UiPicture p;
    if (flip) {
        RgbaImage m = *img;
        for (int y = 0; y < m.height; ++y)
            for (int x = 0; x < m.width; ++x)
                std::memcpy(&m.pixels[(size_t(y) * size_t(m.width) + size_t(x)) * 4],
                            &img->pixels[(size_t(y) * size_t(m.width) + size_t(m.width - 1 - x)) * 4], 4);
        p = ui_scale(m, w, h, hard);
    } else {
        p = ui_scale(*img, w, h, hard);
    }
    trim(p.px.size());  // (img is not used from here on)
    return &scaled_.emplace(at, std::move(p)).first->second;
}

} // namespace scr
