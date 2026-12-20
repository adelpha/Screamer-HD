#pragma once
// Replacement textures (ours): full-colour PNGs that the hardware renderer draws in place of
// the tracks' palette textures and sky panoramas.
//
// A texture is known by a hash of what it looks like: its size, frame count and the colours of
// every texel of every frame in the track's palette (with the holes of the transparent types).
// The same picture on two tracks (the cars, mostly) is one texture; the same texels in another
// palette are another. A replacement is any PNG whose name ends in _<hash>.png (12 hex digits),
// or _<hash>_f<N>.png for frame N of an animated one (and every other frame the game shows the
// same picture in: the cars' 8 frames are mostly 2 pictures), anywhere under the texture folder; the
// rest of the name and the folders are free (texextract names and sorts them: cars, tracks,
// scenery, sky). A replacement may be any whole multiple of the original's size (other sizes
// are resampled); its alpha marks the holes of the transparent material types. Translucent and
// darkening materials (types 12-15) go through the palette tables and are not replaced.

#include "core/framebuffer.h"

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace scr {

struct Material;
class MaterialLibrary;
struct PcxImage;

struct RgbaImage {
    int width = 0, height = 0;
    std::vector<uint8_t> pixels;  // width * height * 4, RGBA, top row first
};

// The material has texels a replacement can stand in for (not flat, translucent or darkening).
bool texture_replaceable(const Material& m);
// The material's texels have holes (types 3-7: texel 0 is not drawn).
bool texture_has_holes(const Material& m);
int texture_frames(const Material& m);

// Frame f of the material in the palette: alpha 0 for holes, else 255.
RgbaImage material_rgba(const MaterialLibrary& lib, const Material& m, int frame, const Palette& palette);
// The panorama in the palette (opaque).
RgbaImage panorama_rgba(const PcxImage& pano, const Palette& palette);

// What the material (every frame) or panorama looks like, 48 bits.
// The cars' and objects' textures are named by ObjectTexture::key instead (core/track.h): which
// object and face use them, the same on every track though their texels differ a little. A
// replacement under the colour hash serves only the tracks where it looks just so, and wins.
uint64_t texture_hash(const MaterialLibrary& lib, const Material& m, const Palette& palette);
uint64_t texture_hash(const PcxImage& pano, const Palette& palette);
std::string hash_name(uint64_t hash);  // 12 hex digits

// Tintable car paint (ours). A replacement may come as layers instead of one picture, files
// named like it with _tint<N> (N = 1..kTintGroups) or _notint after the frame (or after the
// hash): greyscale tint layers, coloured by their group's colour, and a layer used as it is,
// each covering its own texels (alpha), put together into the texture. A car's colours are
// per model (AUTO00 .. AUTO06) and paint scheme (frames 0-3, 4-7: the two cars of the model).
// Group 4 (kTintWheels, files named _tintwheel) is the wheels' (frames 0 and 1 on the tracks:
// one per car of the model).
constexpr int kTintCars = 7, kTintSchemes = 2, kTintGroups = 4, kTintWheels = 4;
struct Rgb8 {
    uint8_t r = 0, g = 0, b = 0;
    bool operator==(const Rgb8&) const = default;
};
struct TintTable {
    std::array<std::optional<Rgb8>, size_t(kTintCars * kTintSchemes * kTintGroups)> colour{};
    // car 0..6, scheme 0..1, group 1..4
    static size_t at(int car, int scheme, int group) { return size_t((car * kTintSchemes + scheme) * kTintGroups + group - 1); }
    std::optional<Rgb8> get(int car, int scheme, int group) const;
    void set(int car, int scheme, int group, std::optional<Rgb8> c);
    bool operator==(const TintTable&) const = default;
};
// tints.txt in the texture folder: lines "AUTO00 1=#c81010 2=#ffffff" (first paint scheme) or
// "AUTO00/2 3=#1040c0" (second); # starts a comment.
TintTable parse_tints(const std::string& text);
// The menu's colours (OPTIONS > VIDEO > PAINT): index 0 STOCK (the pack's tints.txt colour, or
// the original paint's), then named colours.
struct TintPreset {
    const char* name;
    Rgb8 rgb;
};
const std::vector<TintPreset>& tint_presets();
// A tint layer texel's grey (0..255) in a group whose covered texels average `mean` grey, in
// colour c: the average grey shows c exactly, darker greys darker, lighter ones towards white.
Rgb8 tint_texel(int grey, double mean, Rgb8 c);

// Hue layers (_hue1 .. _hue4: their group plus kHueLayer): drawn in their own colours, turned
// round the colour wheel to the colour picked for their group, keeping the colours' differences.
constexpr int kHueLayer = 16;
struct HueStat {
    double x = 0, y = 0, s = 0, v = 0, n = 0;  // (the hues as a mean of unit vectors weighted by saturation)
    void add(Rgb8 c);
};
// A hue layer texel c in a group whose texels average `st`, for the colour picked `want`: its hue
// turned by the picked colour's against the group's mean hue, its saturation and brightness scaled
// by the picked colour's against the group's mean.
Rgb8 hue_texel(Rgb8 c, const HueStat& st, Rgb8 want);

// (ours) The picture of the floodlights' rig (core/flood_lights.h), TRACK_floodframe.png: one for each
// light, seen from the front; and from behind (its lamps dark).
struct FloodFrame {
    RgbaImage color, back;
    RgbaImage bright;  // (rgb: none; alpha: how much shows unlit: _fullbright, else where it blooms)
    RgbaImage bloom;   // (premultiplied, as load_bloom; empty: none)
};

class TexturePack {
public:
    // Every replacement under dir (recursively). Empty if the folder is missing.
    static TexturePack scan(const std::string& dir);
    bool empty() const { return files_.empty() && studio_.empty() && moon_.empty() && flood_frames_.empty(); }
    // studio.png in the folder: what the cars reflect on the car select, all round in one picture
    // (twice as wide as high, straight up along its top edge). Empty: none.
    const std::string& studio() const { return studio_; }
    // moon.png in the folder: the moon drawn in place of the sun on the night track (square, the
    // moon filling it, transparent round it). Empty: none.
    const std::string& moon() const { return moon_; }
    // (ours) TRACK_floodframe.png, anywhere in the folder, with its _bloom and _fullbright maps
    // (null: none, or it cannot be read).
    std::shared_ptr<const FloodFrame> load_flood_frame(const std::string& track) const;
    size_t size() const { return size_; }  // (how many textures)
    const std::string& dir() const { return dir_; }
    // A replacement for the texture's frame (a file for that frame, else one for them all).
    bool has(uint64_t hash) const { return files_.count(hash) != 0; }
    // A file (or layers) for just that frame (_f<N>).
    bool has_frame(uint64_t hash, int frame) const {
        const auto it = files_.find(hash);
        if (it != files_.end() && it->second.count(frame) != 0) return true;
        const auto l = layers_.find(hash);
        return l != layers_.end() && l->second.count(frame) != 0;
    }
    // Tint layers for the texture's frame (or for them all): they win over a plain file.
    bool has_layers(uint64_t hash, int frame) const;
    // A gloss map for the texture's frame (_gloss: white reflects the most, black nothing), or
    // one for them all.
    bool has_gloss(uint64_t hash, int frame) const;
    std::optional<RgbaImage> load_gloss(uint64_t hash, int frame) const;
    // (ours) An emission map for the texture's frame (_emit: its opaque texels glow in their own
    // colour and light what is near; black or transparent: nothing), or one for them all.
    bool has_emit(uint64_t hash, int frame) const;
    std::optional<RgbaImage> load_emit(uint64_t hash, int frame) const;
    // (ours) A light map for the texture's frame (_light: as _emit, its opaque texels light what is
    // near in their colour, but the texture is drawn as it is), or one for them all.
    bool has_light(uint64_t hash, int frame) const;
    std::optional<RgbaImage> load_light(uint64_t hash, int frame) const;
    // (ours) A full-brightness map for the texture's frame (_fullbright: how much of each texel shows
    // the texture's own colour unlit, by its alpha, or by its brightness if it has no transparent
    // texels), or one for them all. Unlike _emit it lights nothing else.
    bool has_fullbright(uint64_t hash, int frame) const;
    // (the mask in the alpha of each texel, the colour white)
    std::optional<RgbaImage> load_fullbright(uint64_t hash, int frame) const;
    // (ours) A glow map for the texture's frame (_bloom: its colour the glow's, its alpha how strong,
    // or, in a picture without transparent texels, its brightness), or one for them all: the hardware
    // renderer's bloom, a soft halo of that colour about those texels (lit signs, neon).
    bool has_bloom(uint64_t hash, int frame) const;
    // (premultiplied: each texel's colour times how strong, alpha 255)
    std::optional<RgbaImage> load_bloom(uint64_t hash, int frame) const;
    bool any_bloom() const { return !bloom_.empty(); }
    // (whether the frame has an _emit, _fullbright or _bloom map of its own, not just the one for all frames)
    bool own_emit(uint64_t hash, int frame) const { return own(emit_, hash, frame); }
    bool own_light(uint64_t hash, int frame) const { return own(light_, hash, frame); }
    bool own_fullbright(uint64_t hash, int frame) const { return own(fullbright_, hash, frame); }
    bool own_bloom(uint64_t hash, int frame) const { return own(bloom_, hash, frame); }
    // (ours) Where a car's lamps are (_glow: its patches of opaque texels) and the colours of their glow
    // in the hardware renderer. On the car's front, any colour but red and orange: a headlight, lit
    // while the car's headlights are on, its lens flare there too. All others are brake lights (white
    // or grey: the usual red). The frames whose maps there are (-1: one for them all).
    std::vector<int> glow_frames(uint64_t hash) const;
    std::optional<RgbaImage> load_glow(uint64_t hash, int frame) const;
    // group (0: _notint) and picture of each layer
    std::vector<std::pair<int, RgbaImage>> load_layers(uint64_t hash, int frame) const;
    // the tint groups (1..kTintGroups) of each frame's layers (frame -1: every frame)
    std::vector<std::pair<int, int>> layer_groups(uint64_t hash) const;
    // tints.txt
    const TintTable& tints() const { return tints_; }
    // (ours) What the pack has for a texture on a track (Track::map): for_track(hash, track) where files
    // are there for that track alone (its name in theirs before the hash, ..._MAP4_<hash>...), with
    // the files for every track where there are none of its own; else the hash.
    static constexpr uint64_t kHashBits = 0xffffffffffffull;
    static uint64_t for_track(uint64_t hash, int track) { return hash | uint64_t(track) << 48; }
    uint64_t on_track(uint64_t hash, int track) const { return track > 0 && has(for_track(hash, track)) ? for_track(hash, track) : hash; }
    // The material's replacement: by its colours, else by its object key (0: none).
    uint64_t find(uint64_t colour_hash, uint64_t object_key, int track = 0) const {
        const uint64_t c = on_track(colour_hash, track), o = object_key ? on_track(object_key, track) : 0;
        return has(c) ? c : o && has(o) ? o : 0;
    }
    std::optional<RgbaImage> load(uint64_t hash, int frame = 0) const;
    // (ours) The 3D models that stand in for a track's objects (core/model_replace.h): by object_key.
    // Their pictures, <name>.png in a folder named models, are files of model_texture_key(name).
    const std::map<uint64_t, std::string>& models() const { return models_; }
    // The file a replacement would come from (empty if none).
    std::string path(uint64_t hash, int frame = 0) const;

private:
    static bool own(const std::map<uint64_t, std::map<int, std::string>>& maps, uint64_t hash, int frame) {
        const auto it = maps.find(hash);
        return it != maps.end() && it->second.count(frame) > 0;
    }
    std::string dir_;
    size_t size_ = 0;
    // per hash: the file for every frame (key -1: for all frames)
    std::map<uint64_t, std::map<int, std::string>> files_;
    // per hash and frame: the tint layers (group, file)
    std::map<uint64_t, std::map<int, std::vector<std::pair<int, std::string>>>> layers_;
    // per hash and frame: the gloss map
    std::map<uint64_t, std::map<int, std::vector<std::string>>> gloss_;  // (a layer's part each, or one)
    // per hash and frame: the emission map
    std::map<uint64_t, std::map<int, std::string>> emit_;
    std::map<uint64_t, std::map<int, std::string>> light_;  // (_light)
    // per hash and frame: the full-brightness map
    std::map<uint64_t, std::map<int, std::string>> fullbright_;
    // per hash and frame: the glow map
    std::map<uint64_t, std::map<int, std::string>> bloom_;
    // per hash and frame: the lamps' map
    std::map<uint64_t, std::map<int, std::string>> glow_;
    TintTable tints_;
    std::string studio_;
    std::map<std::string, std::string> flood_frames_;  // (by name, small letters, without .png: map4_floodframe_bloom)
    std::string moon_;
    std::map<uint64_t, std::string> models_;
};

// The image resampled to w x h: whole multiples of its size larger by repeating texels, smaller
// by box filtering, else bilinear.
RgbaImage resample(const RgbaImage& img, int w, int h);

// Parses "name_<hash>[_f<N>][_tint<N>|_notint|_gloss|_emit|_light|_glow|_fullbright|_bloom][_anything].png": the
// hash, the frame (-1: none) and, if given, the layer (-1: none, 0: _notint, N: _tint<N>, kGlossLayer:
// _gloss, kEmitLayer: _emit, kGlowLayer: _glow, kFullbrightLayer: _fullbright, kBloomLayer: _bloom,
// kLightLayer: _light); and the track it is for alone (MAP1 .. MAP9 as a word of its own between the
// name's first and the hash: 1 .. 9, 0: every track).
constexpr int kGlossLayer = 100;
constexpr int kEmitLayer = 101;
constexpr int kGlowLayer = 102;  // _glow
constexpr int kFullbrightLayer = 103;  // _fullbright
constexpr int kBloomLayer = 104;       // _bloom
constexpr int kLightLayer = 105;       // _light
bool parse_texture_name(const std::string& file_name, uint64_t& hash, int& frame, int* layer = nullptr, int* track = nullptr);

} // namespace scr
