#include "core/hud.h"

#include "core/archive.h"
#include "core/dtr.h"
#include "core/sim_clock.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace scr {
namespace {

int32_t rd32(const std::vector<uint8_t>& d, size_t o) {
    int32_t v = 0;
    if (o + 4 <= d.size()) std::memcpy(&v, d.data() + o, 4);
    return v;
}

constexpr float kPi = 3.1415927410125732f;

std::string clock_text(float t) {
    // "%02d:%02d:%02d": minutes, seconds, hundredths (hud_draw)
    const int s = int(t);
    const int hundredths = int((t - float(s)) * 100.0f);
    char buf[32];
    std::snprintf(buf, sizeof buf, "%02d:%02d:%02d", s / 60, s % 60, hundredths);
    return buf;
}

// The game's sin/cos table (g_sincos_table): 2048 steps, 1.15 fixed point (0x7fff is 1.0),
// read as signed words with no shift in draw_map_objects. (Truncating x * 32768 gives all but
// a few dozen of its entries exactly, those one off.)
int table15(double v) { return std::clamp(int(v * 32768.0), -32768, 32767); }
int sin15(int a) { return table15(std::sin(double(a & 0x7ff) * 3.14159265358979 / 1024.0)); }
int cos15(int a) { return table15(std::cos(double(a & 0x7ff) * 3.14159265358979 / 1024.0)); }
int shr14(int64_t v) {  // draw_map_objects: arithmetic >> 14, then one more down when negative
    int r = int(v >> 14);
    return r < 0 ? r - 1 : r;
}

} // namespace

std::optional<HudFonts> HudFonts::parse(const std::vector<uint8_t>& d) {
    if (d.empty()) return std::nullopt;
    HudFonts f;
    const int n = d[0] + 1;
    size_t o = 1;
    for (int i = 0; i < n; ++i, o += 12) f.fonts.push_back({rd32(d, o), rd32(d, o + 4), rd32(d, o + 8), {}});
    for (HudFont& font : f.fonts) {
        for (int c = 0; c < font.count; ++c, o += 8) font.glyphs.push_back({rd32(d, o), rd32(d, o + 4)});
    }
    const int32_t size = rd32(d, o);
    o += 4;
    if (size < 0 || o + size_t(size) > d.size()) return std::nullopt;
    f.data.assign(d.begin() + std::ptrdiff_t(o), d.begin() + std::ptrdiff_t(o + size_t(size)));
    return f;
}

std::optional<HudSprites> HudSprites::parse(const std::vector<uint8_t>& d) {
    const int32_t n = rd32(d, 0), size = rd32(d, 4);
    const size_t data_at = 8 + size_t(n) * 20;
    if (n <= 0 || size < 0 || data_at + size_t(size) > d.size()) return std::nullopt;
    HudSprites s;
    for (int32_t i = 0; i < n; ++i) {
        const size_t o = 8 + size_t(i) * 20;
        s.sprites.push_back({rd32(d, o), rd32(d, o + 4), rd32(d, o + 8), rd32(d, o + 12), uint32_t(rd32(d, o + 16))});
    }
    s.data.assign(d.begin() + std::ptrdiff_t(data_at), d.begin() + std::ptrdiff_t(data_at + size_t(size)));
    return s;
}

HudSurface::HudSurface(Framebuffer& fb, int scale, HudPictures* pictures)
    : fb_(fb), w_(320 * std::max(1, scale)), h_(200 * std::max(1, scale)), sx_(float(fb.width()) / float(w_)),
      sy_(float(fb.height()) / float(h_)), ys_(size_t(h_) + 1) {
    // A wide picture (square pixels): the w_ columns keep their 4:3 shape, height * 4/3
    // pixels of the picture's width, and what is left over lies to the sides.
    const float sx43 = float(fb.height()) * (4.0f / 3.0f) / float(w_);
    if (fb.wide && sx43 < sx_) {
        sx_ = sx43;
        spare_ = fb.width() - int(float(w_) * sx_);
        pad_ = int(std::ceil(float(spare_) / sx_)) + 1;
    }
    // where each of the w_ x h_ pixels starts in the framebuffer (and, on a wide picture,
    // the columns off either side of them)
    xs_.resize(size_t(w_ + 2 * pad_) + 1);
    for (int x = -pad_; x <= w_ + pad_; ++x)
        xs_[size_t(x + pad_)] = x >= 0 ? int(float(x) * sx_) : int(std::floor(float(x) * sx_));
    for (int y = 0; y <= h_; ++y) ys_[size_t(y)] = int(float(y) * sy_);
    if (pictures) {
        pictures_ = pictures;
        sx_ = sy_ = 1.0f;
        for (size_t i = 0; i < xs_.size(); ++i) xs_[i] = int(i);
        for (size_t i = 0; i < ys_.size(); ++i) ys_[i] = int(i);
    }
    reset_clip();
}

HudPictures* HudSurface::prepare_pictures(Framebuffer& fb, int scale) {
    HudSurface s(fb, scale);
    if (s.sx_ < 1.0f || s.sy_ < 1.0f) return nullptr;
    const int w = s.w_ + 2 * s.pad_;
    // where each of the HUD's columns and rows goes (pixel())
    std::vector<uint16_t> cols(size_t(fb.width()) * 3, 0), rows(size_t(fb.height()), 0);
    for (int k = 0; k < 3; ++k) {
        const int off = k * s.spare_ / 2;
        for (int x = 0; x < w; ++x)
            for (int px = std::max(0, s.xs_[size_t(x)] + off); px < std::min(fb.width(), s.xs_[size_t(x) + 1] + off); ++px)
                cols[size_t(k) * size_t(fb.width()) + size_t(px)] = uint16_t(x + 1);
    }
    for (int y = 0; y < s.h_; ++y)
        for (int py = s.ys_[size_t(y)]; py < std::min(fb.height(), s.ys_[size_t(y) + 1]); ++py) rows[size_t(py)] = uint16_t(y + 1);
    if (!fb.hud) fb.hud = std::make_shared<HudPictures>();
    HudPictures& p = *fb.hud;
    if (p.cols != cols || p.rows != rows || p.scale != scale) {
        static uint64_t serials = 0;
        p.cols = std::move(cols);
        p.rows = std::move(rows);
        p.scale = scale;
        p.serial = ++serials;
        p.used = false;
        for (Framebuffer& f : p.side) {
            f = Framebuffer(w, s.h_);
            f.set_layered(true);
            f.clear_layer();
        }
    }
    return &p;
}

int HudSurface::side(int x) const {
    if (!spare_) return 1;
    switch (anchor_) {
    case HudAnchor::Left: return 0;
    case HudAnchor::Right: return 2;
    case HudAnchor::Sides: return x < w_ / 3 ? 0 : x < w_ - w_ / 3 ? 1 : 2;
    default: return 1;
    }
}

int HudSurface::offset(int x) const {
    if (pictures_) return 0;
    switch (anchor_) {
    case HudAnchor::Left: return 0;
    case HudAnchor::Right: return spare_;
    case HudAnchor::Sides: return x < w_ / 3 ? 0 : x < w_ - w_ / 3 ? spare_ / 2 : spare_;
    default: return spare_ / 2;
    }
}

void HudSurface::set_anchor(HudAnchor a) {
    anchor_ = a;
    reset_clip();
}

void HudSurface::reset_clip() {
    // everything of the picture that the w_ columns and those beside them cover
    clip_[0] = anchor_ == HudAnchor::Centre || anchor_ == HudAnchor::Right ? -pad_ : 0;
    clip_[2] = anchor_ == HudAnchor::Centre || anchor_ == HudAnchor::Left ? w_ + pad_ : w_;
    clip_[1] = 0;
    clip_[3] = h_;
}

void HudSurface::set_clip(int x0, int y0, int x1, int y1) {
    clip_[0] = std::max(0, x0);
    clip_[1] = std::max(0, y0);
    clip_[2] = std::min(w_, x1);
    clip_[3] = std::min(h_, y1);
}

void HudSurface::pixel(int x, int y, uint8_t c) {
    if (x < clip_[0] || y < clip_[1] || x >= clip_[2] || y >= clip_[3]) return;
    const int off = spare_ ? offset(x) : 0;
    const int xa = xs_[size_t(x + pad_)] + off;
    Framebuffer& fb = target(x);
    int x0 = std::max(0, xa), x1 = std::min(fb.width(), std::max(xa + 1, xs_[size_t(x + pad_) + 1] + off));
    if (extend_ && x == 0) x0 = 0;
    if (extend_ && x == w_ - 1) x1 = fb.width();
    const int y0 = ys_[size_t(y)], y1 = std::min(fb.height(), std::max(y0 + 1, ys_[size_t(y) + 1]));
    if (x0 >= x1) return;
    fb.touch(x0, y0, x1, y1);
    if (fb.plane()) fb.erase_plane(x0, y0, x1, y1);
    // (a few bytes a row, most often: written one by one, which is quicker than memset)
    const size_t stride = size_t(fb.width()), n = size_t(x1 - x0);
    const auto put = [&](uint8_t* p, uint8_t v) {
        for (int py = y0; py < y1; ++py, p += stride) {
            if (n > 8) std::memset(p, v, n);
            else
                for (size_t i = 0; i < n; ++i) p[i] = v;
        }
    };
    const size_t at = size_t(y0) * stride + size_t(x0);
    put(fb.pixels() + at, c);
    if (uint8_t* const cover = fb.cover()) put(cover + at, Framebuffer::kCovered);
}

void HudSurface::run(int x, int y, const uint8_t* c, int n) {
    if (y < clip_[1] || y >= clip_[3]) return;
    if (x < clip_[0]) {
        c += clip_[0] - x;
        n -= clip_[0] - x;
        x = clip_[0];
    }
    n = std::min(n, clip_[2] - x);
    if (n <= 0) return;
    const int off = spare_ ? offset(x) : 0;
    // (smaller than the picture's own pixels, spread over the sides, carried to the edges: pixel by pixel)
    if (sx_ < 1.0f || extend_ || (spare_ && side(x + n - 1) != side(x))) {
        for (int i = 0; i < n; ++i) pixel(x + i, y, c[i]);
        return;
    }
    const int* const xs = xs_.data() + x + pad_;
    Framebuffer& fb = target(x);
    const int x0 = std::max(0, xs[0] + off), x1 = std::min(fb.width(), xs[n] + off);
    const int y0 = ys_[size_t(y)], y1 = std::min(fb.height(), std::max(y0 + 1, ys_[size_t(y) + 1]));
    if (x0 >= x1 || y0 >= y1) return;
    const size_t len = size_t(x1 - x0);
    if (row_.size() < size_t(fb.width()) + 8) row_.resize(size_t(fb.width()) + 8);
    uint8_t* const row = row_.data();
    for (int i = 0; i < n; ++i) {
        int a = xs[i] + off - x0;
        const int b = std::min(xs[i + 1] + off - x0, int(len));
        for (a = std::max(a, 0); a < b; ++a) row[a] = c[i];
    }
    fb.touch(x0, y0, x1, y1);
    if (fb.plane()) fb.erase_plane(x0, y0, x1, y1);
    const size_t stride = size_t(fb.width()), at = size_t(y0) * stride + size_t(x0);
    uint8_t* const cover = fb.cover();
    for (int py = y0; py < y1; ++py) {
        const size_t o = at + size_t(py - y0) * stride;
        std::memcpy(fb.pixels() + o, row, len);
        if (cover) std::memset(cover + o, Framebuffer::kCovered, len);
    }
}

void HudSurface::line(int x0, int y0, int x1, int y1, uint8_t c) {
    const int dx = std::abs(x1 - x0), dy = -std::abs(y1 - y0);
    const int stx = x0 < x1 ? 1 : -1, sty = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (int guard = 0; guard < 4096; ++guard) {
        pixel(x0, y0, c);
        if (x0 == x1 && y0 == y1) break;
        const int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += stx; }
        if (e2 <= dx) { err += dx; y0 += sty; }
    }
}

bool HudSurface::replacement(uint64_t key, int x, int y, int w, int h, bool flip) {
    if (!key || !fb_.art || pictures_ || w <= 0 || h <= 0) return false;
    key = fb_.art->picture(key);
    if (!key) return false;
    // (xs_ and ys_, also past their ends: a logo sliding in)
    const auto px = [&](int i) { return int(std::floor(float(i) * sx_)); };
    const auto py = [&](int i) { return int(std::floor(float(i) * sy_)); };
    const int left = px(x), top = py(y), pw = px(x + w) - left, ph = py(y + h) - top;
    if (pw <= 0 || ph <= 0) return true;
    const UiPicture* const pic = fb_.art->scaled(key, pw, ph, w, h, w_ / 320, flip);
    if (!pic) return false;
    uint8_t* const plane = fb_.open_plane();
    const int y0 = std::max({0, top, py(clip_[1])}), y1 = std::min({fb_.height(), top + ph, py(clip_[3])});
    // the columns [a, b) of it, shown off to the right of where they are
    const auto columns = [&](int a, int b, int off) {
        a = std::max({a, left, px(clip_[0]), -off});
        b = std::min({b, left + pw, px(clip_[2]), fb_.width() - off});
        if (a >= b) return;
        for (int r = y0; r < y1; ++r) {
            const uint8_t* const src = pic->px.data() + size_t(r - top) * size_t(pw) * 4;
            const uint8_t* const kind = pic->kind.data() + size_t(r - top) * size_t(pic->cells);
            uint8_t* const dst = plane + (size_t(r) * size_t(fb_.width())) * 4;
            for (int c = (a - left) / pic->cell; c < pic->cells; ++c) {
                const int ca = std::max(a, left + c * pic->cell), cb = std::min(b, left + (c + 1) * pic->cell);
                if (ca >= b) break;
                if (kind[c] == UiPicture::kEmpty) continue;
                fb_.touch(ca + off, r, cb + off, r + 1);
                const uint8_t* s = src + size_t(ca - left) * 4;
                uint8_t* d = dst + size_t(ca + off) * 4;
                if (kind[c] == UiPicture::kSolid) {
                    std::memcpy(d, s, size_t(cb - ca) * 4);
                    continue;
                }
                for (int i = ca; i < cb; ++i, s += 4, d += 4) {
                    const int under = 255 - s[3];
                    for (int ch = 0; ch < 4; ++ch) d[ch] = uint8_t(std::min(255, s[ch] + (d[ch] * under + 127) / 255));
                }
            }
        }
    };
    if (spare_ && anchor_ == HudAnchor::Sides) {
        // (offset(): its thirds to the left, in the middle, to the right)
        columns(left, px(w_ / 3), 0);
        columns(px(w_ / 3), px(w_ - w_ / 3), spare_ / 2);
        columns(px(w_ - w_ / 3), left + pw, spare_);
        return true;
    }
    const int off = spare_ ? offset(x) : 0;
    columns(left, left + pw, off);
    if (extend_) {
        // its first and last columns on to the picture's edges
        for (int r = y0; r < y1; ++r) {
            const uint8_t* const src = pic->px.data() + size_t(r - top) * size_t(pw) * 4;
            const auto carry = [&](int a, int b, const uint8_t* s) {
                a = std::max(a, 0);
                b = std::min(b, fb_.width());
                if (a >= b || !s[3]) return;
                fb_.touch(a, r, b, r + 1);
                uint8_t* d = plane + (size_t(r) * size_t(fb_.width()) + size_t(a)) * 4;
                for (int i = a; i < b; ++i, d += 4) std::memcpy(d, s, 4);
            };
            if (x == 0) carry(0, left + off, src);
            if (x + w == w_) carry(left + pw + off, fb_.width(), src + size_t(pw - 1) * 4);
        }
    }
    return true;
}

void HudSurface::rle(const std::vector<uint8_t>& p, uint64_t key) {
    if (key && replacement(key, 0, 0, w_, h_)) return;
    size_t i = 0;
    int pos = 0;
    while (i + 4 <= p.size()) {
        const int32_t n = rd32(p, i);
        i += 4;
        if (n == 0) break;
        if (n < 0) {
            pos -= n;
            continue;
        }
        // (a run goes on in the next row past the end of one)
        for (int32_t k = 0; k < n && i < p.size();) {
            const int m = int(std::min<size_t>(size_t(std::min<int32_t>(n - k, w_ - pos % w_)), p.size() - i));
            run(pos % w_, pos / w_, p.data() + i, m);
            k += m;
            i += size_t(m);
            pos += m;
        }
    }
}

void HudSurface::sprite(const HudSprites& s, int index, int x, int y) {
    if (index < 0 || size_t(index) >= s.sprites.size()) return;
    const HudSprite& sp = s.sprites[size_t(index)];
    if (fb_.art && replacement(fb_.art->sprite(s.sheet, index), x + sp.x, y + sp.y, sp.w, sp.h)) return;
    for (int r = 0; r < sp.h; ++r)
    {
        const size_t o = size_t(sp.offset) + size_t(r) * size_t(sp.w);
        for (int c = 0; c < sp.w;) {
            int e = c;
            while (e < sp.w && o + size_t(e) < s.data.size() && s.data[o + size_t(e)]) ++e;
            if (e > c) run(x + sp.x + c, y + sp.y + r, s.data.data() + o + size_t(c), e - c);
            c = e + 1;
        }
    }
}

int HudSurface::text(const HudFonts& f, int x, int y, const std::string& str, int font, int mode) {
    if (font < 0 || size_t(font) >= f.fonts.size()) return x;
    const HudFont& fn = f.fonts[size_t(font)];
    int maxw = 1;
    for (const auto& g : fn.glyphs) maxw = std::max(maxw, g[0]);
    const int cell = maxw + 2;  // monospaced cells (control char 1)
    bool mono = false, pad = true;
    // mirrored: each run of pixels drawn at its mirror place within [x0, x0 + total)
    const int x0 = x, total = mirror_text_ ? measure(f, str, font) : 0;
    const auto put = [&](int rx, int ry, uint8_t* c, int n) {
        if (mirror_text_) {
            std::reverse(c, c + n);
            rx = 2 * x0 + total - rx - n;
        }
        run(rx, ry, c, n);
    };
    for (unsigned char ch : str) {
        const int c = int(ch);
        if (c < fn.first || c >= fn.first + fn.count) {
            if (c == 1) mono = true;
            else if (c == 2) mono = false;
            else if (c == 3) pad = false;
            else if (c == 4) pad = true;
            else if (c == ' ') x += cell / 2;
            continue;
        }
        const auto& g = fn.glyphs[size_t(c - fn.first)];
        const int w = g[0];
        int gx = x + (pad ? 1 : 0);
        if (mono) gx = x + (cell - (w + 1)) / 2;
        const int row_bytes = (w + 1) / 2;
        bool replaced = false;
        if (const uint64_t key = fb_.art ? fb_.art->glyph(f.sheet, font, c, mode) : 0) {
            // (a few letters of the 320x200 set are wide cells with a narrow letter at their left, as the
            // lap times' colon, where the 640x400 set's, which the files are made from, are the letter only)
            int rw = w;
            if (w_ == 320)
                if (const RgbaImage* const img = fb_.art->image(key); img && img->height > 0 && img->width * fn.height * 3 < w * img->height * 2)
                    rw = std::max(1, (img->width * fn.height + img->height / 2) / img->height);
            replaced = replacement(key, mirror_text_ ? 2 * x0 + total - gx - rw : gx, y, rw, fn.height, mirror_text_);
        }
        for (int r = 0; r < fn.height && !replaced; ++r)
        {
            uint8_t colors[256];
            int from = 0, len = 0;
            for (int px = 0; px < w; ++px) {
                const size_t o = size_t(g[1]) + size_t(r) * size_t(row_bytes) + size_t(px / 2);
                const int v = o >= f.data.size() ? 0 : (px & 1) == 0 ? f.data[o] >> 4 : f.data[o] & 0xf;
                if (v && len < int(sizeof colors)) {
                    if (!len) from = px;
                    colors[len++] = uint8_t(v | (mode << 4));
                } else if (len) {
                    put(gx + from, y + r, colors, len);
                    len = 0;
                }
            }
            if (len) put(gx + from, y + r, colors, len);
        }
        x += mono ? cell : w + 1 + (pad ? 1 : 0);
    }
    return x;
}

int HudSurface::measure(const HudFonts& f, const std::string& str, int font) const {
    if (font < 0 || size_t(font) >= f.fonts.size()) return 0;
    const HudFont& fn = f.fonts[size_t(font)];
    int maxw = 1;
    for (const auto& g : fn.glyphs) maxw = std::max(maxw, g[0]);
    int x = 0;
    bool mono = false;
    for (unsigned char ch : str) {
        const int c = int(ch);
        if (c < fn.first || c >= fn.first + fn.count) {
            if (c == 1) mono = true;
            if (c == 2) mono = false;
            if (c == ' ') x += (maxw + 2) / 2;
            continue;
        }
        x += mono ? maxw + 2 : fn.glyphs[size_t(c - fn.first)][0] + 2;
    }
    return x;
}

void HudSurface::darken(int x, int y, int w, int h, const std::array<uint8_t, 256>& table) {
    // In framebuffer pixels, so the 3D view underneath keeps its resolution.
    const int off = pictures_ ? pad_ : spare_ ? offset(x) : 0;
    Framebuffer& fb = target(x);
    const int x0 = int(float(x) * sx_) + off, x1 = int(float(x + w) * sx_) + off;
    const int y0 = int(float(y) * sy_), y1 = int(float(y + h) * sy_);
    const int xa = std::max(0, x0), xb = std::min(x1, fb.width());
    const int ya = std::max(0, y0), yb = std::min(y1, fb.height());
    if (xa >= xb) return;
    fb.touch(xa, ya, xb, yb);
    fb.darken_plane(xa, ya, xb, yb);
    // (the table in a local: the bytes written could be anything as far as the compiler knows)
    const std::array<uint8_t, 256> t = table;
    for (int py = ya; py < yb; ++py) {
        uint8_t* const row = &fb.at(xa, py);
        const int n = xb - xa;
        if (uint8_t* const cover = fb.cover()) {
            darken_layer(row, cover + size_t(py) * size_t(fb.width()) + size_t(xa), n, t);
            continue;
        }
        for (int i = 0; i < n; ++i) row[i] = t[row[i]];
    }
}

void HudSurface::darken_layer(uint8_t* row, uint8_t* cover, int n, const std::array<uint8_t, 256>& t) {
    // (layer mode: our own pixels through the table, the 3D view under the others one step darker)
    for (int i = 0; i < n; ++i) {
        if (cover[i] == Framebuffer::kCovered) row[i] = t[row[i]];
        else if (cover[i] < Framebuffer::kCovered - 1) ++cover[i];
    }
}

void HudSurface::darken_all(const std::array<uint8_t, 256>& table) {
    const std::array<uint8_t, 256> t = table;
    fb_.touch(0, 0, fb_.width(), fb_.height());
    fb_.darken_plane(0, 0, fb_.width(), fb_.height());
    for (int y = 0; y < fb_.height(); ++y) {
        uint8_t* const row = &fb_.at(0, y);
        if (uint8_t* const cover = fb_.cover()) {
            darken_layer(row, cover + size_t(y) * size_t(fb_.width()), fb_.width(), t);
            continue;
        }
        for (int x = 0; x < fb_.width(); ++x) row[x] = t[row[x]];
    }
}

bool Hud::load(const std::string& game_dat, bool hires) {
    auto a = Archive::open(game_dat);
    if (!a) return false;
    const char r = hires ? 'H' : 'L';
    auto fnt = a->read(std::string("GAME") + r + ".FNT");
    auto spr = a->read(std::string("GAME") + r + ".SPR");
    auto let = a->read(std::string("IMPLET_") + r + ".PKC");
    auto res = a->read(std::string("IMPRES_") + r + ".PKC");
    if (!fnt || !spr || !let || !res) return false;
    scale = hires ? 2 : 1;
    auto f = HudFonts::parse(*fnt);
    auto s = HudSprites::parse(*spr);
    if (!f || !s) return false;
    fonts = std::move(*f);
    sprites = std::move(*s);
    fonts.sheet = UiSheet::GameFont;
    sprites.sheet = UiSheet::GameSprites;
    labels = std::move(*let);
    gauges = std::move(*res);
    if (auto cd = a->read(std::string("CDFRONT") + r + ".PKC")) cdfront = std::move(*cd);
    return true;
}

void Hud::draw_cd_panel(Framebuffer& fb, const CdPanel& p) {
    // pause_menu (STARTH.EXE: every position doubled)
    const int k = scale;
    HudSurface s(fb, k);
    static const uint64_t cdfront_key = ui_picture_key("CDFRONT");
    s.rle(cdfront, cdfront_key);
    // the CD's tracks (font 5, mode 9); the playing one flashes; a second row after ten
    int x = 0, y = 0;
    for (int i = 0; i <= p.last_track - p.first_track; ++i) {
        if (i == 10 && y == 0) {
            y = 7;
            x = 0;
        }
        const int n = p.first_track + i;
        if (n != p.track || !p.blink) s.text(fonts, (x + 0x40) * k, (y + 0x4e) * k, "" + std::to_string(n), 5, 9);
        x += 0xd;
    }
    // the selected button (x, sprite, sprite when pressed: table 0x101f1c)
    static constexpr int kButtons[7][3] = {{59, 7, 11},    {83, 8, 12},    {113, 9, 13}, {137, 10, 14},
                                           {167, 57, 59},  {167, 58, 60},  {217, 61, 62}};
    const int b = std::clamp(p.button, 0, 6);
    s.sprite(sprites, p.pressed ? kButtons[b][2] : kButtons[b][1], kButtons[b][0] * k, 0x61 * k);
    if (3 < b) {
        // hud_draw_message_box: the volume as a bar of lines 3 pixels apart (the original: one
        // per 1024 of 0x7fff; ours: the bar of 30 lines in volume_max steps)
        static const char* kLabels[4] = {"AN", "EN", "FX", "MU"};
        static constexpr uint8_t kColours[4] = {0x16, 0xd6, 0xd0, 0xd0};  // 0x101fa0
        const int m = std::clamp(p.mode, 0, 3);
        s.text(fonts, 0x40 * k, 0x45 * k, kLabels[m], 5, 3);
        const int lines = p.volume_max > 0 ? std::clamp(p.volume[m], 0, p.volume_max) * 30 / p.volume_max : 0;
        for (int i = 0; i < lines; ++i) {
            const int lx = (i * 3 + 0x55) * k;
            s.line(lx, 0x45 * k, lx, 0x4a * k, kColours[std::min(i / 10, 3)]);
        }
    }
}
bool Hud::load_texts(const std::string& local_dat) {
    auto a = Archive::open(local_dat);
    auto t = a ? a->read("GAME.TXT") : std::nullopt;
    if (!t) return false;
    texts.clear();
    std::string line;
    for (char c : *t) {
        if (c == 13) continue;
        if (c == 10) {
            if (line.empty() || line[0] != '*') texts.push_back(line);
            line.clear();
        } else {
            line.push_back(c);
        }
    }
    if (!line.empty() && line[0] != '*') texts.push_back(line);
    return true;
}

bool Hud::load_cockpit(const std::string& game_dat, const std::string& id, const std::string& cars_dtr,
                       const std::string& section) {
    auto a = Archive::open(game_dat);
    if (!a) return false;
    const char r = scale > 1 ? 'H' : 'L';
    auto pkc = a->read("COCK" + id + r + ".PKC");
    if (!pkc) return false;
    auto values = DtrFile(cars_dtr).section(section + r);
    if (!values || values->size() < 29) return false;
    auto v = [&](size_t i) { return (*values)[i].i; };
    layout.needle_len = v(0);
    layout.gear_sprite = v(1);
    layout.speed_x = v(2); layout.speed_y = v(3);
    layout.rpm_x = v(5); layout.rpm_y = v(6);
    for (size_t g = 0; g < 7; ++g) layout.gear[g] = {v(8 + 3 * g), v(9 + 3 * g)};
    cockpit = std::move(*pkc);
    cockpit_key = ui_picture_key("COCK" + id);
    return true;
}

void Hud::draw_needle(HudSurface& s, int cx, int cy, int len, float angle, uint8_t color) {
    // hud_draw_needle: a line from the pivot and from two points one pixel either side of it
    // to the tip; angle 0 points 2 radians anticlockwise of up. (STARTH.EXE doubles the pivot
    // and the length, the two points stay one pixel out.)
    cx *= scale;
    cy *= scale;
    len *= scale;
    float a = angle - 2.0f;
    const int tx = int(std::sin(double(a)) * len + cx), ty = int(double(cy) - std::cos(double(a)) * len);
    a += 1.5707963705062866f;
    const int ax = int(std::sin(double(a)) + cx), ay = int(double(cy) - std::cos(double(a)));
    a += -kPi;
    const int bx = int(std::sin(double(a)) + cx), by = int(double(cy) - std::cos(double(a)));
    s.line(cx, cy, tx, ty, color);
    s.line(ax, ay, tx, ty, color);
    s.line(bx, by, tx, ty, color);
}

void Hud::draw(Framebuffer& fb, const HudState& st, const std::array<uint8_t, 256>& darken075, float frame_time,
               int pow_row, int view, int radar, bool advance) {
    (void)frame_time;
    // STARTH.EXE: the same, every position doubled for its 640x400 graphics
    const int k = scale;
    // (the hardware renderer: at its own size, for the graphics card to put on the picture; not with
    // the dashboard, which reaches from edge to edge under the rest, nor with replacements of any of
    // it, which are drawn at the picture's resolution)
    HudPictures* const pictures = fb.layered() && !(fb.art && fb.art->in_race()) && !(view == 1 && !cockpit.empty()) ? HudSurface::prepare_pictures(fb, k) : nullptr;
    if (pictures) pictures->used = true;
    HudSurface s(fb, k, pictures);
    // On a wide picture (ours) everything stays by its own edge of the screen: lap and times
    // on the left, position and gauges on the right, the time left and messages in the middle.
    // hud_draw_cockpit: the labels, then the gauges of the chosen view.
    s.set_anchor(HudAnchor::Sides);
    static const uint64_t labels_key = ui_picture_key("IMPLET"), gauges_key = ui_picture_key("IMPRES");
    s.rle(labels, labels_key);
    s.set_anchor(HudAnchor::Centre);
    if (view == 1 && !cockpit.empty()) {
        // The dashboard: speed and rev needles (lerp k 0x5a), the gear as a sprite.
        // (wide: the dashboard in the middle, its outermost columns carried on to the edges)
        s.set_extend(true);
        s.rle(cockpit, cockpit_key);
        s.set_extend(false);
        const float speed_target = st.speed / st.maxspd * 4.084070563316345f;
        if (advance) speed_needle_ = (speed_needle_ - speed_target) * pow_table(pow_row, 0x5a) + speed_target;
        draw_needle(s, layout.speed_x, layout.speed_y, layout.needle_len, speed_needle_, 0xff);
        float rpm_target = st.rpm / st.maxrpm * 3.612831652164459f;
        if (3.612831652164459f < rpm_target) rpm_target = 3.612831652164459f;
        if (advance) rpm_needle_ = (rpm_needle_ - rpm_target) * pow_table(pow_row, 0x5a) + rpm_target;
        draw_needle(s, layout.rpm_x, layout.rpm_y, layout.needle_len, rpm_needle_, 0xff);
        const size_t g = size_t(std::clamp(st.gear, 0, 6));
        s.sprite(sprites, st.gear + layout.gear_sprite, layout.gear[g][0], layout.gear[g][1]);
    } else if (view == 2) {
        s.set_anchor(HudAnchor::Right);
        s.rle(gauges, gauges_key);
        char buf[16];
        std::snprintf(buf, sizeof buf, "\x01%03d", int(st.speed * 0.017f));  // km/h
        s.text(fonts, 0x10f * k, 0xbb * k, buf, 2, 7);
        std::snprintf(buf, sizeof buf, "\x01%d", st.gear);
        s.text(fonts, 0x130 * k, 0xbb * k, buf, 2, 1);
        float target = st.rpm / st.maxrpm * kPi;
        if (kPi < target) target = kPi;
        if (advance) rpm_needle_ = (rpm_needle_ - target) * pow_table(pow_row, 0x5a) + target;
        draw_needle(s, 0x10f, 0xa8, 0x1e, rpm_needle_, 0x75);
    }
    // hud_draw: time left (centred), lap n/N, position, three times.
    char buf[64];
    s.set_anchor(HudAnchor::Centre);
    std::snprintf(buf, sizeof buf, "%d", int(st.time_left));
    s.text(fonts, (s.width() - s.measure(fonts, buf, 6)) / 2, 8 * k, buf, 6, 2);
    s.set_anchor(HudAnchor::Left);
    std::snprintf(buf, sizeof buf, "%d%c", st.lap < st.laps ? st.lap + 1 : st.lap, ':');
    const int lap_w = s.measure(fonts, buf, 1);
    s.text(fonts, 8 * k, 0xb * k, buf, 1, 5);
    std::snprintf(buf, sizeof buf, "%d", st.laps);
    s.text(fonts, lap_w + 5 * k, 0x14 * k, buf, 4, 5);
    std::snprintf(buf, sizeof buf, "%d", st.position);
    s.set_anchor(HudAnchor::Right);
    s.text(fonts, 0x114 * k, 0xb * k, buf, 1, 5);
    s.set_anchor(HudAnchor::Left);
    s.text(fonts, 8 * k, 0x38 * k, clock_text(st.total_time), 3, 2);
    s.text(fonts, 8 * k, 0x48 * k, clock_text(st.lap_time), 3, 2);
    s.text(fonts, 8 * k, 0x58 * k, st.best_lap, 3, 2);
    // hud_draw_for_view: the radar.
    if (radar > 0) {
        const int zoom = (radar == 1 ? 0x18 : radar == 2 ? 0x30 : 0x48) * k;
        s.darken(4 * k, 0x7c * k, 0x48 * k, 0x48 * k, darken075);
        s.set_clip(4 * k, 0x7c * k, 0x4c * k, 0xc4 * k);
        const int yaw = int(st.player_yaw * 1024.0f / kPi);
        // the track lines at zoom / 32768 per unit (>> 2, then 1.15 sin/cos, then zoom >> 14),
        // the same scale as the CPU cars' dots below
        const int sn = sin15(yaw), cs = cos15(yaw);
        // (ours) in the mirror world the radar turns round about its middle with the 3D view
        // (the original's MIRRO left it as it was)
        const int side = st.mirror ? -1 : 1;
        auto map = [&](int x, int z, int& ox, int& oy) {
            const int dx = (x - st.player_x) >> 2, dz = (z - st.player_z) >> 2;
            const int a = shr14(int64_t(dx) * cs), b = shr14(int64_t(dz) * sn);
            const int c = shr14(int64_t(dz) * cs - int64_t(dx) * sn);
            ox = 0x28 * k - side * shr14(int64_t(zoom) * (a + b));
            oy = shr14(int64_t(zoom) * c) + 0xa0 * k;
        };
        for (const auto& l : st.radar_lines) {
            int x0, y0, x1, y1;
            map(l[0], l[1], x0, y0);
            map(l[2], l[3], x1, y1);
            s.line(x0, y0, x1, y1, 0xff);
        }
        // (STARTH.EXE: its doubled zoom times 1.5259e-5, then the whole position times 2)
        const float dk = float(zoom / k) * 3.0518e-05f;
        const double c = std::cos(double(st.player_yaw)), sv = std::sin(double(st.player_yaw));
        for (const auto& p : st.cpu_cars) {
            const int dx = p[0] - st.player_x, dz = p[1] - st.player_z;
            const int rx = int(double(dz) * sv + double(dx) * c), rz = int(double(dz) * c - double(dx) * sv);
            s.sprite(sprites, 5, int((39.0f - float(side * rx) * dk) * float(k)), int((float(rz) * dk + 159.0f) * float(k)));
        }
        s.sprite(sprites, 4, 0x26 * k, 0x9e * k);
    }
    s.set_anchor(HudAnchor::Centre);
    // race_end_screen (race_end_draw_mode1, or "TIME OVER" when out of time)
    auto centred = [&](const std::string& t, int y) { s.text(fonts, (s.width() - s.measure(fonts, t, 0)) / 2, y * k, t, 0, 2); };
    if (st.end == 1 && (st.mode == 4 || st.mode == 0x20 || st.mode == 0x40) && texts.size() > 15) {
        // race_end_draw_attack / _carnage / _checkpoints
        centred(texts[st.won ? 14 : 13], 0x5a);
        if (st.perfect && st.mode != 4) centred(texts[15], 0x78);
    } else if (st.end == 1 && texts.size() > 11) {
        if (st.won) centred(texts[11], 0x3e);
        const size_t pos = size_t(std::clamp(st.position, 1, 10));
        centred(texts[pos] + " " + texts[0], 0x5a);
        centred(clock_text(st.total_time), 0x78);
    } else if (st.end == 2 && texts.size() > 22) {
        centred(texts[22], 0x5a);
    }
    // race_countdown_update: the start lights.
    if (st.countdown_stage >= 0) s.sprite(sprites, st.countdown_stage, 0x78 * k, 0x36 * k);
}

} // namespace scr
