#include "core/texture_pack.h"

#include "core/model_replace.h"

#include "core/image.h"
#include "core/pcx.h"
#include "core/track.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <system_error>

namespace scr {
namespace {

struct Fnv {
    uint64_t h = 0xcbf29ce484222325ull;
    void byte(uint8_t b) {
        h ^= b;
        h *= 0x100000001b3ull;
    }
    void u32(uint32_t v) {
        for (int i = 0; i < 4; ++i) byte(uint8_t(v >> (8 * i)));
    }
    uint64_t value() const { return (h ^ (h >> 48)) & 0xffffffffffffull; }
};

} // namespace

bool texture_has_holes(const Material& m) { return m.type >= 3 && m.type <= 7; }

bool texture_replaceable(const Material& m) {
    const int kind = m.type >> 1;
    return m.width > 0 && m.height > 0 && kind != 4 && kind != 6 && kind != 7;
}

int texture_frames(const Material& m) { return std::max(1, int(m.frame_pixels.size())); }

RgbaImage material_rgba(const MaterialLibrary& lib, const Material& m, int frame, const Palette& palette) {
    RgbaImage img;
    img.width = std::max(0, m.width);
    img.height = std::max(0, m.height);
    img.pixels.resize(size_t(img.width) * size_t(img.height) * 4);
    const bool holes = texture_has_holes(m);
    for (int v = 0; v < img.height; ++v)
        for (int u = 0; u < img.width; ++u) {
            const uint8_t idx = lib.texel(m, u, v, frame);
            uint8_t* o = img.pixels.data() + (size_t(v) * size_t(img.width) + size_t(u)) * 4;
            o[0] = palette[idx].r;
            o[1] = palette[idx].g;
            o[2] = palette[idx].b;
            o[3] = holes && idx == 0 ? 0 : 255;
        }
    return img;
}

RgbaImage panorama_rgba(const PcxImage& pano, const Palette& palette) {
    RgbaImage img;
    img.width = pano.width;
    img.height = pano.height;
    img.pixels.resize(size_t(img.width) * size_t(img.height) * 4);
    for (size_t i = 0; i < size_t(img.width) * size_t(img.height) && i < pano.pixels.size(); ++i) {
        const uint8_t idx = pano.pixels[i];
        img.pixels[i * 4 + 0] = palette[idx].r;
        img.pixels[i * 4 + 1] = palette[idx].g;
        img.pixels[i * 4 + 2] = palette[idx].b;
        img.pixels[i * 4 + 3] = 255;
    }
    return img;
}

uint64_t texture_hash(const MaterialLibrary& lib, const Material& m, const Palette& palette) {
    Fnv f;
    f.u32(uint32_t(m.width));
    f.u32(uint32_t(m.height));
    const int frames = texture_frames(m);
    f.u32(uint32_t(frames));
    for (int fr = 0; fr < frames; ++fr) {
        const RgbaImage img = material_rgba(lib, m, fr, palette);
        for (uint8_t b : img.pixels) f.byte(b);
    }
    return f.value();
}

uint64_t texture_hash(const PcxImage& pano, const Palette& palette) {
    Fnv f;
    f.u32(uint32_t(pano.width));
    f.u32(uint32_t(pano.height));
    f.u32(0x736b79);  // "sky"
    const RgbaImage img = panorama_rgba(pano, palette);
    for (uint8_t b : img.pixels) f.byte(b);
    return f.value();
}

std::string hash_name(uint64_t hash) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "%012llx", static_cast<unsigned long long>(hash & 0xffffffffffffull));
    return buf;
}

bool parse_texture_name(const std::string& file_name, uint64_t& hash, int& frame, int* layer, int* track) {
    if (layer) *layer = -1;
    if (track) *track = 0;
    std::string s = file_name;
    for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    if (s.size() < 4 || s.compare(s.size() - 4, 4, ".png") != 0) return false;
    s.resize(s.size() - 4);
    // the words between underscores: the last one of 12 hex digits is the hash, a word f<N>
    // right after it the frame; anything before or after is free (MAP1_sky_<hash>_edit.png)
    std::vector<std::string> words;
    for (size_t a = 0;;) {
        const size_t b = s.find('_', a);
        words.push_back(s.substr(a, b == std::string::npos ? std::string::npos : b - a));
        if (b == std::string::npos) break;
        a = b + 1;
    }
    const auto is_hash = [](const std::string& w) {
        return w.size() == 12 && std::all_of(w.begin(), w.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
    };
    for (size_t k = words.size(); k-- > 1;) {  // (not the first word: the hash follows an underscore)
        if (!is_hash(words[k])) continue;
        uint64_t h = 0;
        for (char c : words[k]) h = (h << 4) | uint64_t(c <= '9' ? c - '0' : c - 'a' + 10);
        hash = h;
        // (not the first word: a track's own textures are named MAP4_m40_<hash>, by the first track
        // that has them)
        for (size_t i = 1; i < k && track; ++i)
            if (words[i].size() == 4 && words[i].compare(0, 3, "map") == 0 && words[i][3] >= '1' && words[i][3] <= '9') *track = words[i][3] - '0';
        frame = -1;
        size_t next = k + 1;
        if (next < words.size()) {
            const std::string& w = words[next];
            if (w.size() >= 2 && w.size() <= 5 && w[0] == 'f' && std::all_of(w.begin() + 1, w.end(), [](char c) { return c >= '0' && c <= '9'; })) {
                frame = std::atoi(w.c_str() + 1);
                ++next;
            }
        }
        if (layer && next < words.size()) {
            const std::string& w = words[next];
            if (w == "notint") *layer = 0;
            else if (w == "gloss") *layer = kGlossLayer;
            else if (w == "emit") *layer = kEmitLayer;
            else if (w == "light") *layer = kLightLayer;
            else if (w == "glow") *layer = kGlowLayer;
            else if (w == "fullbright") *layer = kFullbrightLayer;
            else if (w == "bloom") *layer = kBloomLayer;
            else if (w == "tintwheel") *layer = kTintWheels;
            else if (w.size() == 5 && w.compare(0, 4, "tint") == 0 && w[4] >= '1' && w[4] < char('1' + kTintGroups)) *layer = w[4] - '0';
            else if (w.size() == 4 && w.compare(0, 3, "hue") == 0 && w[3] >= '1' && w[3] < char('1' + kTintGroups)) *layer = kHueLayer + w[3] - '0';
            // (a layer's own part of the gloss map, _tint1_gloss, _notint_gloss: put together
            // with the frame's other parts into its gloss map)
            if (((*layer >= 0 && *layer <= kTintGroups) || (*layer > kHueLayer && *layer <= kHueLayer + kTintGroups)) && next + 1 < words.size() &&
                words[next + 1] == "gloss")
                *layer = kGlossLayer;
        }
        return true;
    }
    return false;
}
TexturePack TexturePack::scan(const std::string& dir) {
    TexturePack p;
    p.dir_ = dir;
    namespace fs = std::filesystem;
    std::error_code ec;
    if (dir.empty() || !fs::is_directory(fs::path(dir), ec)) return p;
    std::vector<fs::path> found;
    for (fs::recursive_directory_iterator it(fs::path(dir), fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
        if (it->is_regular_file(ec)) found.push_back(it->path());
    }
    std::sort(found.begin(), found.end());
    for (const fs::path& f : found) {
        std::string lower = f.filename().string();
        for (char& c : lower) c = char(std::tolower(static_cast<unsigned char>(c)));
        if (lower == "tints.txt" && f.parent_path() == fs::path(dir)) {
            std::ifstream in(f, std::ios::binary);
            p.tints_ = parse_tints(std::string(std::istreambuf_iterator<char>(in), {}));
            continue;
        }
        if (lower == "studio.png" && f.parent_path() == fs::path(dir)) {
            p.studio_ = f.string();
            continue;
        }
        if (lower == "moon.png" && f.parent_path() == fs::path(dir)) {
            p.moon_ = f.string();
            continue;
        }
        if (lower.size() > 4 && lower.compare(lower.size() - 4, 4, ".png") == 0 && lower.find("_floodframe") != std::string::npos) {
            p.flood_frames_.emplace(lower.substr(0, lower.size() - 4), f.string());
            continue;
        }
        uint64_t hash;
        int frame, layer, track = 0;
        // (ours) a model in place of a track's object: <anything>_<key>.obj
        if (lower.size() > 4 && lower.compare(lower.size() - 4, 4, ".obj") == 0) {
            if (parse_texture_name(lower.substr(0, lower.size() - 4) + ".png", hash, frame) && !p.models_.emplace(hash, f.string()).second)
                SDL_Log("textures: %s is another model for %s, not used", f.string().c_str(), hash_name(hash).c_str());
            continue;
        }
        if (parse_texture_name(f.filename().string(), hash, frame, &layer, &track)) {
            hash = for_track(hash, track);
        } else {
            // (ours) a model's picture, <name>.png or <name>_emit.png and the like, in a folder named models
            bool in_models = false;
            for (fs::path d = f.parent_path(); !d.empty() && d != fs::path(dir) && d != d.parent_path(); d = d.parent_path()) {
                std::string n = d.filename().string();
                for (char& c : n) c = char(std::tolower(static_cast<unsigned char>(c)));
                in_models = in_models || n == "models";
            }
            if (!in_models || lower.size() <= 4 || lower.compare(lower.size() - 4, 4, ".png") != 0) continue;
            std::string base = lower.substr(0, lower.size() - 4), what;
            for (const char* w : {"_gloss", "_emit", "_light", "_glow", "_fullbright", "_bloom"})
                if (base.size() > std::strlen(w) && base.compare(base.size() - std::strlen(w), std::strlen(w), w) == 0) {
                    what = w;
                    base.resize(base.size() - what.size());
                    break;
                }
            if (!parse_texture_name("model_" + hash_name(model_texture_key(base)) + what + ".png", hash, frame, &layer)) continue;
        }
        if (layer == kGlossLayer) {
            p.gloss_[hash][frame].push_back(f.string());
            continue;
        }
        if (layer == kEmitLayer) {
            p.emit_[hash].emplace(frame, f.string());
            continue;
        }
        if (layer == kLightLayer) {
            p.light_[hash].emplace(frame, f.string());
            continue;
        }
        if (layer == kGlowLayer) {
            p.glow_[hash].emplace(frame, f.string());
            continue;
        }
        if (layer == kFullbrightLayer) {
            p.fullbright_[hash].emplace(frame, f.string());
            continue;
        }
        if (layer == kBloomLayer) {
            p.bloom_[hash].emplace(frame, f.string());
            continue;
        }
        if (layer >= 0) {
            p.layers_[hash][frame].emplace_back(layer, f.string());
            continue;
        }
        auto& frames = p.files_[hash];
        if (frames.count(frame)) {
            SDL_Log("textures: %s is another file for %s, not used", f.string().c_str(), frames[frame].c_str());
            continue;
        }
        frames[frame] = f.string();
    }
    // a track's own files: with those for every track where it has none of that kind for the frame
    {
        std::set<uint64_t> own;
        const auto each = [&](const auto& fn) { fn(p.files_), fn(p.layers_), fn(p.gloss_), fn(p.emit_), fn(p.light_), fn(p.fullbright_), fn(p.bloom_), fn(p.glow_); };
        each([&](const auto& maps) {
            for (const auto& l : maps)
                if (l.first > kHashBits) own.insert(l.first);
        });
        for (const uint64_t id : own) {
            // (the picture: a plain file or tint layers, its own instead of either)
            std::set<int> pictures;
            if (const auto it = p.files_.find(id); it != p.files_.end())
                for (const auto& fr : it->second) pictures.insert(fr.first);
            if (const auto it = p.layers_.find(id); it != p.layers_.end())
                for (const auto& fr : it->second) pictures.insert(fr.first);
            const auto join = [&](auto& maps, bool picture) {
                const auto all = maps.find(id & kHashBits);
                if (all == maps.end()) return;
                auto& mine = maps[id];
                std::set<int> have = pictures;
                if (!picture) {
                    have.clear();
                    for (const auto& fr : mine) have.insert(fr.first);
                }
                if (!have.count(-1))  // (one for every frame: none of the others)
                    for (const auto& fr : all->second)
                        if (!have.count(fr.first)) mine.insert(fr);
                if (mine.empty()) maps.erase(id);
            };
            join(p.files_, true), join(p.layers_, true);
            join(p.gloss_, false), join(p.emit_, false), join(p.light_, false), join(p.fullbright_, false), join(p.bloom_, false), join(p.glow_, false);
        }
    }
    // (layers win over a plain file for the same frame)
    for (const auto& [hash, frames] : p.layers_) {
        auto it = p.files_.find(hash);
        if (it == p.files_.end()) continue;
        for (const auto& fr : frames)
            if (auto f = it->second.find(fr.first); f != it->second.end()) {
                SDL_Log("textures: %s has tint layers, not used", f->second.c_str());
                it->second.erase(f);
            }
        if (it->second.empty()) p.files_.erase(it);
    }
    for (const auto& l : p.layers_) p.files_.try_emplace(l.first);  // (has(): there is something)
    for (const auto& l : p.gloss_) p.files_.try_emplace(l.first);
    for (const auto& l : p.emit_) p.files_.try_emplace(l.first);
    for (const auto& l : p.light_) p.files_.try_emplace(l.first);
    for (const auto& l : p.glow_) p.files_.try_emplace(l.first);
    for (const auto& l : p.fullbright_) p.files_.try_emplace(l.first);
    for (const auto& l : p.bloom_) p.files_.try_emplace(l.first);
    std::set<uint64_t> textures;
    for (const auto& l : p.files_) textures.insert(l.first & kHashBits);
    p.size_ = textures.size();
    return p;
}

bool TexturePack::has_layers(uint64_t hash, int frame) const {
    const auto it = layers_.find(hash);
    return it != layers_.end() && (it->second.count(frame) || it->second.count(-1));
}

bool TexturePack::has_gloss(uint64_t hash, int frame) const {
    const auto it = gloss_.find(hash);
    return it != gloss_.end() && (it->second.count(frame) || it->second.count(-1));
}

bool TexturePack::has_emit(uint64_t hash, int frame) const {
    const auto it = emit_.find(hash);
    return it != emit_.end() && (it->second.count(frame) || it->second.count(-1));
}

bool TexturePack::has_fullbright(uint64_t hash, int frame) const {
    const auto it = fullbright_.find(hash);
    return it != fullbright_.end() && (it->second.count(frame) || it->second.count(-1));
}

namespace {
// (a frame's map and the one for all frames, both there: the two together, the frame's size;
// each texel by `both` of the frame's and the other's)
template <class Load, class Both>
std::optional<RgbaImage> with_all_frames(const std::map<int, std::string>& files, int frame, Load load, Both both) {
    const auto own = files.find(frame), all = files.find(-1);
    if (own == files.end()) return all == files.end() ? std::nullopt : load(all->second);
    auto img = load(own->second);
    if (frame < 0 || all == files.end()) return img;
    auto rest = load(all->second);
    if (!img || img->width <= 0 || img->height <= 0) return rest;
    if (!rest || rest->width <= 0 || rest->height <= 0) return img;
    if (rest->width != img->width || rest->height != img->height) rest = resample(*rest, img->width, img->height);
    for (size_t i = 0; i + 3 < img->pixels.size(); i += 4) both(img->pixels.data() + i, rest->pixels.data() + i);
    return img;
}
std::optional<RgbaImage> read_rgba(const std::string& file) {
    SurfacePtr s = load_image_rgba(file);
    if (!s) {
        SDL_Log("textures: cannot read %s: %s", file.c_str(), SDL_GetError());
        return std::nullopt;
    }
    RgbaImage img;
    img.width = s->w;
    img.height = s->h;
    img.pixels.resize(size_t(s->w) * size_t(s->h) * 4);
    for (int y = 0; y < s->h; ++y)
        std::memcpy(img.pixels.data() + size_t(y) * size_t(s->w) * 4, static_cast<const uint8_t*>(s->pixels) + size_t(y) * size_t(s->pitch),
                    size_t(s->w) * 4);
    return img;
}
std::optional<RgbaImage> read_fullbright(const std::string& file);
std::optional<RgbaImage> read_bloom(const std::string& file);
}  // namespace

// (a frame's _fullbright, _bloom, _emit or _light map adds to the one for all frames, where both are)
std::optional<RgbaImage> TexturePack::load_fullbright(uint64_t hash, int frame) const {
    const auto it = fullbright_.find(hash);
    if (it == fullbright_.end()) return std::nullopt;
    // (unlit where either is)
    return with_all_frames(it->second, frame, read_fullbright, [](uint8_t* a, const uint8_t* b) { a[3] = std::max(a[3], b[3]); });
}

namespace {
std::optional<RgbaImage> read_fullbright(const std::string& file) {
    SurfacePtr s = load_image_rgba(file);
    if (!s) {
        SDL_Log("textures: cannot read %s: %s", file.c_str(), SDL_GetError());
        return std::nullopt;
    }
    RgbaImage img;
    img.width = s->w;
    img.height = s->h;
    img.pixels.resize(size_t(s->w) * size_t(s->h) * 4);
    bool clear = false;  // (any transparent texel: the mask is the alpha, else the brightness)
    for (int y = 0; y < s->h; ++y) {
        const uint8_t* row = static_cast<const uint8_t*>(s->pixels) + size_t(y) * size_t(s->pitch);
        for (int x = 0; x < s->w; ++x) clear = clear || row[x * 4 + 3] < 255;
    }
    for (int y = 0; y < s->h; ++y) {
        const uint8_t* row = static_cast<const uint8_t*>(s->pixels) + size_t(y) * size_t(s->pitch);
        for (int x = 0; x < s->w; ++x) {
            const uint8_t* px = row + x * 4;
            uint8_t* out = img.pixels.data() + (size_t(y) * size_t(s->w) + size_t(x)) * 4;
            out[0] = out[1] = out[2] = 255;
            out[3] = clear ? px[3] : uint8_t((px[0] * 77 + px[1] * 150 + px[2] * 29 + 128) >> 8);
        }
    }
    return img;
}
}  // namespace

bool TexturePack::has_bloom(uint64_t hash, int frame) const {
    const auto it = bloom_.find(hash);
    return it != bloom_.end() && (it->second.count(frame) || it->second.count(-1));
}

std::optional<RgbaImage> TexturePack::load_bloom(uint64_t hash, int frame) const {
    const auto it = bloom_.find(hash);
    if (it == bloom_.end()) return std::nullopt;
    // (the stronger glow of the two, colour by colour)
    return with_all_frames(it->second, frame, read_bloom, [](uint8_t* a, const uint8_t* b) {
        for (int c = 0; c < 3; ++c) a[c] = std::max(a[c], b[c]);
    });
}

namespace {
std::optional<RgbaImage> read_bloom(const std::string& file) {
    SurfacePtr s = load_image_rgba(file);
    if (!s) {
        SDL_Log("textures: cannot read %s: %s", file.c_str(), SDL_GetError());
        return std::nullopt;
    }
    RgbaImage img;
    img.width = s->w;
    img.height = s->h;
    img.pixels.resize(size_t(s->w) * size_t(s->h) * 4);
    bool clear = false;  // (any transparent texel: the strength is the alpha, else the brightness)
    for (int y = 0; y < s->h; ++y) {
        const uint8_t* row = static_cast<const uint8_t*>(s->pixels) + size_t(y) * size_t(s->pitch);
        for (int x = 0; x < s->w; ++x) clear = clear || row[x * 4 + 3] < 255;
    }
    for (int y = 0; y < s->h; ++y) {
        const uint8_t* row = static_cast<const uint8_t*>(s->pixels) + size_t(y) * size_t(s->pitch);
        for (int x = 0; x < s->w; ++x) {
            const uint8_t* px = row + x * 4;
            uint8_t* out = img.pixels.data() + (size_t(y) * size_t(s->w) + size_t(x)) * 4;
            // (without transparency the colour is the glow as it is: black none, bright strong)
            const int a = clear ? px[3] : 255;
            for (int c = 0; c < 3; ++c) out[c] = uint8_t((px[c] * a + 127) / 255);
            out[3] = 255;
        }
    }
    return img;
}
}  // namespace

std::shared_ptr<const FloodFrame> TexturePack::load_flood_frame(const std::string& track) const {
    std::string name = track + "_floodframe";
    for (char& c : name) c = char(std::tolower(static_cast<unsigned char>(c)));
    const auto file = [&](const char* suffix) {
        const auto it = flood_frames_.find(name + suffix);
        return it == flood_frames_.end() ? std::string() : it->second;
    };
    if (file("").empty()) return nullptr;
    // (read as the other textures' maps are)
    TexturePack p;
    p.files_[1][-1] = file("");
    auto color = p.load(1);
    if (!color || color->width <= 0 || color->height <= 0 || color->width > 4096 || color->height > 4096) return nullptr;
    auto out = std::make_shared<FloodFrame>();
    out->color = std::move(*color);
    const int w = out->color.width, h = out->color.height;
    const auto fit = [&](std::optional<RgbaImage> img) {
        if (!img || img->width <= 0 || img->height <= 0) return RgbaImage{};
        return img->width == w && img->height == h ? std::move(*img) : resample(*img, w, h);
    };
    if (const std::string f = file("_bloom"); !f.empty()) {
        p.bloom_[1][-1] = f;
        out->bloom = fit(p.load_bloom(1, 0));
    }
    if (const std::string f = file("_fullbright"); !f.empty()) {
        p.fullbright_[1][-1] = f;
        out->bright = fit(p.load_fullbright(1, 0));
        for (size_t i = 0; i + 3 < out->bright.pixels.size(); i += 4) out->bright.pixels[i] = out->bright.pixels[i + 1] = out->bright.pixels[i + 2] = 0;
    }
    if (out->bright.pixels.empty()) {
        // (its lamps are on: where it blooms, the strongest of it wholly)
        out->bright = {w, h, std::vector<uint8_t>(size_t(w) * size_t(h) * 4)};
        const std::vector<uint8_t>& b = out->bloom.pixels;
        int most = 1;
        for (size_t i = 0; i + 3 < b.size(); i += 4) most = std::max({most, int(b[i]), int(b[i + 1]), int(b[i + 2])});
        for (size_t i = 0; i + 3 < b.size(); i += 4) out->bright.pixels[i + 3] = uint8_t(std::max({b[i], b[i + 1], b[i + 2]}) * 255 / most);
    }
    out->back = out->color;
    for (size_t i = 0; i + 3 < out->back.pixels.size(); i += 4)
        for (size_t c = 0; c < 3; ++c) out->back.pixels[i + c] = uint8_t(out->back.pixels[i + c] * (300 - out->bright.pixels[i + 3]) / 300);
    return out;
}

std::vector<int> TexturePack::glow_frames(uint64_t hash) const {
    std::vector<int> out;
    if (const auto it = glow_.find(hash); it != glow_.end())
        for (const auto& kv : it->second) out.push_back(kv.first);
    return out;
}

std::optional<RgbaImage> TexturePack::load_glow(uint64_t hash, int frame) const {
    const auto it = glow_.find(hash);
    if (it == glow_.end()) return std::nullopt;
    const auto f = it->second.find(frame);
    if (f == it->second.end()) return std::nullopt;
    SurfacePtr s = load_image_rgba(f->second);
    if (!s) {
        SDL_Log("textures: cannot read %s: %s", f->second.c_str(), SDL_GetError());
        return std::nullopt;
    }
    RgbaImage img;
    img.width = s->w;
    img.height = s->h;
    img.pixels.resize(size_t(s->w) * size_t(s->h) * 4);
    for (int y = 0; y < s->h; ++y)
        std::memcpy(img.pixels.data() + size_t(y) * size_t(s->w) * 4, static_cast<const uint8_t*>(s->pixels) + size_t(y) * size_t(s->pitch),
                    size_t(s->w) * 4);
    return img;
}

bool TexturePack::has_light(uint64_t hash, int frame) const {
    const auto it = light_.find(hash);
    return it != light_.end() && (it->second.count(frame) || it->second.count(-1));
}

std::optional<RgbaImage> TexturePack::load_light(uint64_t hash, int frame) const {
    // (read as an emission map is)
    TexturePack p;
    if (const auto it = light_.find(hash); it != light_.end()) p.emit_[hash] = it->second;
    return p.load_emit(hash, frame);
}

std::optional<RgbaImage> TexturePack::load_emit(uint64_t hash, int frame) const {
    const auto it = emit_.find(hash);
    if (it == emit_.end()) return std::nullopt;
    // (the frame's where it glows, else the other's: black or transparent glows not)
    return with_all_frames(it->second, frame, read_rgba, [](uint8_t* a, const uint8_t* b) {
        if (a[3] == 0 || (a[0] | a[1] | a[2]) == 0) std::memcpy(a, b, 4);
    });
}

std::optional<RgbaImage> TexturePack::load_gloss(uint64_t hash, int frame) const {
    const auto it = gloss_.find(hash);
    if (it == gloss_.end()) return std::nullopt;
    const auto own = it->second.find(frame), all = it->second.find(-1);
    if (own == it->second.end() && all == it->second.end()) return std::nullopt;
    // (several files, a layer's part each: one over the other, each where it covers (alpha),
    // in name order; the first's size. The frame's own over those for all frames.)
    std::vector<std::string> files, mine;
    if (all != it->second.end()) files = all->second;
    if (own != it->second.end() && frame >= 0) mine = own->second;
    std::sort(files.begin(), files.end());
    std::sort(mine.begin(), mine.end());
    if (!mine.empty() && !files.empty()) {
        // (the frame's size)
        files.insert(files.begin(), mine.front());
        files.insert(files.end(), mine.begin(), mine.end());
    } else if (!mine.empty()) files = mine;
    RgbaImage img;
    for (const std::string& file : files) {
        SurfacePtr s = load_image_rgba(file);
        if (!s) {
            SDL_Log("textures: cannot read %s: %s", file.c_str(), SDL_GetError());
            continue;
        }
        if (img.pixels.empty()) {
            img.width = s->w;
            img.height = s->h;
            img.pixels.assign(size_t(s->w) * size_t(s->h) * 4, 0);
        }
        for (int y = 0; y < img.height; ++y)
            for (int x = 0; x < img.width; ++x) {
                const int sx = x * s->w / img.width, sy = y * s->h / img.height;
                const uint8_t* src = static_cast<const uint8_t*>(s->pixels) + size_t(sy) * size_t(s->pitch) + size_t(sx) * 4;
                uint8_t* dst = img.pixels.data() + (size_t(y) * size_t(img.width) + size_t(x)) * 4;
                const int a = src[3];
                for (int c = 0; c < 3; ++c) dst[c] = uint8_t((src[c] * a + dst[c] * (255 - a) + 127) / 255);
                dst[3] = uint8_t(std::max<int>(dst[3], a));
            }
    }
    if (img.pixels.empty()) return std::nullopt;
    return img;
}

std::vector<std::pair<int, RgbaImage>> TexturePack::load_layers(uint64_t hash, int frame) const {
    std::vector<std::pair<int, RgbaImage>> out;
    const auto it = layers_.find(hash);
    if (it == layers_.end()) return out;
    auto f = it->second.find(frame);
    if (f == it->second.end()) f = it->second.find(-1);
    if (f == it->second.end()) return out;
    for (const auto& [group, file] : f->second) {
        SurfacePtr s = load_image_rgba(file);
        if (!s) {
            SDL_Log("textures: cannot read %s: %s", file.c_str(), SDL_GetError());
            continue;
        }
        RgbaImage img;
        img.width = s->w;
        img.height = s->h;
        img.pixels.resize(size_t(s->w) * size_t(s->h) * 4);
        for (int y = 0; y < s->h; ++y)
            std::memcpy(img.pixels.data() + size_t(y) * size_t(s->w) * 4, static_cast<const uint8_t*>(s->pixels) + size_t(y) * size_t(s->pitch),
                        size_t(s->w) * 4);
        out.emplace_back(group, std::move(img));
    }
    return out;
}

std::vector<std::pair<int, int>> TexturePack::layer_groups(uint64_t hash) const {
    std::vector<std::pair<int, int>> out;
    const auto it = layers_.find(hash);
    if (it == layers_.end()) return out;
    for (const auto& [frame, files] : it->second)
        for (const auto& [group, file] : files)
            if (group >= 1 && group <= kTintGroups) out.emplace_back(frame, group);
            else if (group > kHueLayer && group <= kHueLayer + kTintGroups) out.emplace_back(frame, group - kHueLayer);  // (the same paint line)
    return out;
}

std::optional<Rgb8> TintTable::get(int car, int scheme, int group) const {
    if (car < 0 || car >= kTintCars || scheme < 0 || scheme >= kTintSchemes || group < 1 || group > kTintGroups) return std::nullopt;
    return colour[at(car, scheme, group)];
}

void TintTable::set(int car, int scheme, int group, std::optional<Rgb8> c) {
    if (car < 0 || car >= kTintCars || scheme < 0 || scheme >= kTintSchemes || group < 1 || group > kTintGroups) return;
    colour[at(car, scheme, group)] = c;
}

TintTable parse_tints(const std::string& text) {
    TintTable t;
    size_t a = 0;
    while (a < text.size()) {
        size_t b = text.find('\n', a);
        if (b == std::string::npos) b = text.size();
        std::string line = text.substr(a, b - a);
        a = b + 1;
        if (const size_t hash = line.find('#'); hash != std::string::npos) {
            // a comment, unless it is a colour (=#)
            size_t c = hash;
            while (c != std::string::npos && c > 0 && line[c - 1] == '=') c = line.find('#', c + 1);
            if (c != std::string::npos) line.resize(c);
        }
        std::vector<std::string> words;
        for (size_t i = 0; i < line.size();) {
            while (i < line.size() && std::isspace(static_cast<unsigned char>(line[i]))) ++i;
            size_t j = i;
            while (j < line.size() && !std::isspace(static_cast<unsigned char>(line[j]))) ++j;
            if (j > i) words.push_back(line.substr(i, j - i));
            i = j;
        }
        if (words.empty()) continue;
        std::string car = words[0];
        for (char& c : car) c = char(std::toupper(static_cast<unsigned char>(c)));
        int scheme = 0;
        const bool both = car.size() == 6;  // (no /1 or /2: the wheels' colour is for both cars)
        if (car.size() == 8 && car[6] == '/' && (car[7] == '1' || car[7] == '2')) {
            scheme = car[7] - '1';
            car.resize(6);
        }
        if (car.size() != 6 || car.compare(0, 5, "AUTO0") != 0 || car[5] < '0' || car[5] >= char('0' + kTintCars)) continue;
        const int ci = car[5] - '0';
        for (size_t w = 1; w < words.size(); ++w) {
            const std::string& s = words[w];
            // (W=: the wheels, group 4)
            const bool wheel = !s.empty() && (s[0] == 'W' || s[0] == 'w');
            if (s.size() != 9 || s[1] != '=' || s[2] != '#' || (!wheel && (s[0] < '1' || s[0] >= char('1' + kTintGroups)))) continue;
            char* end = nullptr;
            const unsigned long v = std::strtoul(s.c_str() + 3, &end, 16);
            if (end != s.c_str() + 9) continue;
            const Rgb8 c{uint8_t(v >> 16), uint8_t(v >> 8), uint8_t(v)};
            const int g = wheel ? kTintWheels : s[0] - '0';
            t.set(ci, scheme, g, c);
            if (g == kTintWheels && both) t.set(ci, 1, g, c);
        }
    }
    return t;
}

const std::vector<TintPreset>& tint_presets() {
    static const std::vector<TintPreset> k{
        {"STOCK", {}},
        {"RED", {200, 16, 16}},         {"SCARLET", {230, 40, 30}},     {"MAROON", {110, 10, 20}},
        {"ORANGE", {240, 110, 10}},     {"GOLD", {220, 170, 30}},       {"YELLOW", {245, 215, 20}},
        {"LIME", {150, 220, 30}},       {"GREEN", {20, 150, 40}},       {"RACING GREEN", {10, 70, 35}},
        {"TEAL", {10, 140, 140}},       {"CYAN", {30, 200, 230}},       {"SKY BLUE", {90, 160, 235}},
        {"BLUE", {20, 70, 210}},        {"NAVY", {15, 30, 100}},        {"PURPLE", {110, 40, 170}},
        {"VIOLET", {160, 90, 220}},     {"PINK", {240, 110, 170}},      {"MAGENTA", {210, 30, 150}},
        {"BROWN", {110, 65, 30}},       {"TAN", {200, 165, 115}},       {"CREAM", {240, 230, 200}},
        {"WHITE", {245, 245, 245}},     {"SILVER", {185, 190, 195}},    {"GREY", {120, 122, 125}},
        {"GUNMETAL", {60, 65, 72}},     {"BLACK", {22, 22, 24}},
    };
    return k;
}

Rgb8 tint_texel(int grey, double mean, Rgb8 c) {
    mean = std::clamp(mean, 1.0, 254.0);
    const double k = grey / mean;
    // brighter than the mean: the colour scaled up until its brightest channel is full (keeps
    // its saturation, as lit paint does), then towards white (white at grey 255)
    const double top = std::max({c.r, c.g, c.b, uint8_t(1)}) / 255.0;
    const double first = std::min(k, std::max(1.0, 1.0 / top));
    const double whiten = k > first ? std::min(1.0, (k - first) / std::max(1e-6, 255.0 / mean - first)) : 0.0;
    const auto ch = [&](uint8_t v) {
        const double o = std::min(1.0, v / 255.0 * first);
        return uint8_t(std::clamp(std::lround((o + (1.0 - o) * whiten) * 255.0), 0l, 255l));
    };
    return {ch(c.r), ch(c.g), ch(c.b)};
}

namespace {
void to_hsv(Rgb8 c, double& h, double& s, double& v) {
    const double r = c.r / 255.0, g = c.g / 255.0, b = c.b / 255.0;
    const double hi = std::max({r, g, b}), lo = std::min({r, g, b}), d = hi - lo;
    v = hi;
    s = hi > 0 ? d / hi : 0.0;
    h = 0.0;
    if (d > 0) {
        if (hi == r) h = (g - b) / d;
        else if (hi == g) h = 2.0 + (b - r) / d;
        else h = 4.0 + (r - g) / d;
        h /= 6.0;
        if (h < 0) h += 1.0;
    }
}
Rgb8 from_hsv(double h, double s, double v) {
    h = (h - std::floor(h)) * 6.0;
    const int i = int(h) % 6;
    const double f = h - std::floor(h), p = v * (1 - s), q = v * (1 - s * f), t = v * (1 - s * (1 - f));
    double r = v, g = t, b = p;
    switch (i) {
    case 1: r = q, g = v, b = p; break;
    case 2: r = p, g = v, b = t; break;
    case 3: r = p, g = q, b = v; break;
    case 4: r = t, g = p, b = v; break;
    case 5: r = v, g = p, b = q; break;
    default: break;
    }
    const auto ch = [](double x) { return uint8_t(std::clamp(std::lround(x * 255.0), 0l, 255l)); };
    return {ch(r), ch(g), ch(b)};
}
} // namespace

void HueStat::add(Rgb8 c) {
    double h, sat, val;
    to_hsv(c, h, sat, val);
    x += sat * std::cos(h * 6.283185307179586);
    y += sat * std::sin(h * 6.283185307179586);
    s += sat;
    v += val;
    n += 1;
}

Rgb8 hue_texel(Rgb8 c, const HueStat& st, Rgb8 want) {
    double h, s, v, wh, ws, wv;
    to_hsv(c, h, s, v);
    to_hsv(want, wh, ws, wv);
    const double mean_h = st.x == 0 && st.y == 0 ? 0.0 : std::atan2(st.y, st.x) / 6.283185307179586;
    const double mean_s = st.n > 0 ? st.s / st.n : 0.0, mean_v = st.n > 0 ? st.v / st.n : 0.0;
    // (a group with hardly any colour of its own: the picked colour's saturation)
    const double sat = mean_s > 0.05 ? std::min(1.0, s * ws / mean_s) : ws;
    const double val = mean_v > 0.02 ? std::min(1.0, v * wv / mean_v) : wv;
    return from_hsv(h + wh - mean_h, sat, val);
}

std::string TexturePack::path(uint64_t hash, int frame) const {
    const auto it = files_.find(hash);
    if (it == files_.end()) return {};
    auto f = it->second.find(frame);
    if (f == it->second.end()) f = it->second.find(-1);
    if (f == it->second.end() && frame == 0 && it->second.size() == 1) f = it->second.begin();
    return f == it->second.end() ? std::string() : f->second;
}

std::optional<RgbaImage> TexturePack::load(uint64_t hash, int frame) const {
    const std::string file = path(hash, frame);
    if (file.empty()) return std::nullopt;
    SurfacePtr s = load_image_rgba(file);
    if (!s) {
        SDL_Log("textures: cannot read %s: %s", file.c_str(), SDL_GetError());
        return std::nullopt;
    }
    RgbaImage img;
    img.width = s->w;
    img.height = s->h;
    img.pixels.resize(size_t(s->w) * size_t(s->h) * 4);
    for (int y = 0; y < s->h; ++y)
        std::memcpy(img.pixels.data() + size_t(y) * size_t(s->w) * 4, static_cast<const uint8_t*>(s->pixels) + size_t(y) * size_t(s->pitch),
                    size_t(s->w) * 4);
    return img;
}

RgbaImage resample(const RgbaImage& img, int w, int h) {
    if (img.width == w && img.height == h) return img;
    RgbaImage out;
    out.width = w;
    out.height = h;
    out.pixels.resize(size_t(w) * size_t(h) * 4);
    if (img.width <= 0 || img.height <= 0) return out;
    if (w % img.width == 0 && h % img.height == 0) {
        // whole multiples larger: each texel repeated (nearest)
        const int sx = w / img.width, sy = h / img.height;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
                std::memcpy(out.pixels.data() + (size_t(y) * size_t(w) + size_t(x)) * 4,
                            img.pixels.data() + (size_t(y / sy) * size_t(img.width) + size_t(x / sx)) * 4, 4);
        return out;
    }
    if (img.width % w == 0 && img.height % h == 0) {
        // box filter (colour weighted by alpha, so holes do not darken the edges)
        const int bx = img.width / w, by = img.height / h;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                double r = 0, g = 0, b = 0, a = 0;
                for (int j = 0; j < by; ++j)
                    for (int i = 0; i < bx; ++i) {
                        const uint8_t* p = img.pixels.data() + (size_t(y * by + j) * size_t(img.width) + size_t(x * bx + i)) * 4;
                        const double wa = p[3] / 255.0;
                        r += p[0] * wa;
                        g += p[1] * wa;
                        b += p[2] * wa;
                        a += wa;
                    }
                uint8_t* o = out.pixels.data() + (size_t(y) * size_t(w) + size_t(x)) * 4;
                const double n = double(bx * by);
                o[0] = uint8_t(a > 0 ? std::lround(r / a) : 0);
                o[1] = uint8_t(a > 0 ? std::lround(g / a) : 0);
                o[2] = uint8_t(a > 0 ? std::lround(b / a) : 0);
                o[3] = uint8_t(std::lround(a / n * 255.0));
            }
        return out;
    }
    // bilinear, wrapping (textures repeat)
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const double sx = (x + 0.5) * img.width / w - 0.5, sy = (y + 0.5) * img.height / h - 0.5;
            const int x0 = int(std::floor(sx)), y0 = int(std::floor(sy));
            const double fx = sx - x0, fy = sy - y0;
            double acc[4] = {};
            for (int k = 0; k < 4; ++k) {
                const int xx = ((x0 + (k & 1)) % img.width + img.width) % img.width;
                const int yy = ((y0 + (k >> 1)) % img.height + img.height) % img.height;
                const double wgt = ((k & 1) ? fx : 1 - fx) * ((k >> 1) ? fy : 1 - fy);
                const uint8_t* p = img.pixels.data() + (size_t(yy) * size_t(img.width) + size_t(xx)) * 4;
                for (int c = 0; c < 4; ++c) acc[c] += p[c] * wgt;
            }
            uint8_t* o = out.pixels.data() + (size_t(y) * size_t(w) + size_t(x)) * 4;
            for (int c = 0; c < 4; ++c) o[c] = uint8_t(std::clamp(std::lround(acc[c]), 0l, 255l));
        }
    return out;
}

} // namespace scr
