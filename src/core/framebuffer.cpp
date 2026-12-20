#include "core/framebuffer.h"

#include "core/worker_pool.h"

#include <algorithm>
#include <cstring>

namespace scr {

Palette palette_from_vga(const uint8_t* rgb6, size_t count) {
    Palette p{};
    count = std::min<size_t>(count, p.size());
    for (size_t i = 0; i < count; ++i) {
        p[i] = {vga6_to_8(rgb6[i * 3 + 0] & 63), vga6_to_8(rgb6[i * 3 + 1] & 63), vga6_to_8(rgb6[i * 3 + 2] & 63)};
    }
    return p;
}

Framebuffer::Framebuffer(int width, int height)
    : width_(width), height_(height), pixels_(static_cast<size_t>(width) * height, 0) {
    while ((32 << zone_shift_) < width_) ++zone_shift_;
}

void Framebuffer::clear(uint8_t index) {
    std::fill(pixels_.begin(), pixels_.end(), index);
    clear_plane();
}

void Framebuffer::clear_plane() {
    plane_brightness = 1.0f;
    if (!art) std::vector<uint8_t>().swap(plane_);
    std::fill(plane_.begin(), plane_.end(), uint8_t(0));
}

void Framebuffer::erase_plane(int x0, int y0, int x1, int y1) {
    if (plane_.empty() || x0 >= x1) return;
    for (int y = y0; y < y1; ++y) std::memset(&plane_[(size_t(y) * size_t(width_) + size_t(x0)) * 4], 0, size_t(x1 - x0) * 4);
}

void Framebuffer::darken_plane(int x0, int y0, int x1, int y1) {
    if (plane_.empty() || x0 >= x1) return;
    for (int y = y0; y < y1; ++y) {
        uint8_t* p = &plane_[(size_t(y) * size_t(width_) + size_t(x0)) * 4];
        for (int x = x0; x < x1; ++x, p += 4)
            for (int c = 0; c < 3; ++c) p[c] = uint8_t((p[c] * 3 + 2) / 4);
    }
}

void Framebuffer::set_layered(bool on) {
    if (on == layered()) return;
    hud.reset();
    std::vector<uint8_t>().swap(plane_);
    layer_same = false;
    if (on) {
        cover_.assign(pixels_.size(), 0);
        touched_.assign(size_t(height_), 0xffffffffu);
    } else {
        cover_.clear();
        touched_.clear();
    }
}

void Framebuffer::clear_layer() {
    layer_same = false;
    const size_t zone = size_t(zone_width()), w = size_t(width_);
    if (!art) std::vector<uint8_t>().swap(plane_);
    plane_brightness = 1.0f;
    for (size_t y = 0; y < touched_.size(); ++y) {
        uint32_t m = touched_[y];
        touched_[y] = 0;
        for (size_t z = 0; m; ) {
            if (!(m & 1)) {
                m >>= 1;
                ++z;
                continue;
            }
            size_t e = z;
            while (m & 1) {
                m >>= 1;
                ++e;
            }
            const size_t x0 = std::min(z * zone, w), x1 = std::min(e * zone, w);
            std::memset(pixels_.data() + y * w + x0, 0, x1 - x0);
            std::memset(cover_.data() + y * w + x0, 0, x1 - x0);
            if (!plane_.empty()) std::memset(plane_.data() + (y * w + x0) * 4, 0, (x1 - x0) * 4);
            z = e;
        }
    }
    scene_brightness = 1.0f;
    scene_flip_x = scene_flip_y = false;
    if (hud && hud->used) {
        for (Framebuffer& s : hud->side) s.clear_layer();
        hud->used = false;
    }
}

void Framebuffer::fill_rect(int x, int y, int w, int h, uint8_t index) {
    const int x0 = std::max(x, 0), y0 = std::max(y, 0);
    const int x1 = std::min(x + w, width_), y1 = std::min(y + h, height_);
    touch(x0, y0, x1, y1);
    erase_plane(x0, y0, x1, y1);
    for (int yy = y0; yy < y1; ++yy) {
        std::fill_n(&pixels_[static_cast<size_t>(yy) * width_ + x0], std::max(x1 - x0, 0), index);
        if (!cover_.empty()) std::fill_n(&cover_[static_cast<size_t>(yy) * width_ + x0], std::max(x1 - x0, 0), kCovered);
    }
}

void Framebuffer::to_rgba(uint8_t* dst, int dst_pitch, WorkerPool* pool) const {
    // one 32-bit word per palette entry, in memory order R, G, B, A
    uint32_t lut[256];
    for (int i = 0; i < 256; ++i) {
        const uint8_t px[4] = {palette_[size_t(i)].r, palette_[size_t(i)].g, palette_[size_t(i)].b, 255};
        std::memcpy(&lut[i], px, 4);
    }
    auto rows = [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const uint8_t* src = &pixels_[static_cast<size_t>(y) * width_];
            uint32_t* row = reinterpret_cast<uint32_t*>(dst + static_cast<size_t>(y) * dst_pitch);
            for (int x = 0; x < width_; ++x) row[x] = lut[src[x]];
        }
    };
    if (!pool || height_ < 64) {
        rows(0, height_);
        return;
    }
    const int bands = std::min(height_ / 16, pool->threads() * 2);
    pool->run(bands, [&](int b) { rows(height_ * b / bands, height_ * (b + 1) / bands); });
}

} // namespace scr
