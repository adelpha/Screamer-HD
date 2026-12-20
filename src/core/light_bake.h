#pragma once
// (ours) Baked light for the track mesh (core/track_mesh.h): every triangle a patch of a lightmap
// holding the lamps' light on it (with the shadows of the track and one bounce off what they light)
// and how much of the sky it sees. Worked out once per mesh, on the CPU (seconds), with rays
// against the mesh's own triangles.

#include "core/track_mesh.h"

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace scr {

// A lamp: a glowing rectangle (the emission maps' glow) lighting what is in front of it.
struct BakeLamp {
    double c[3], a1[3], a2[3];  // its middle (world), its half sides (a1 x a2: its front)
    float rgb[3];               // its light (radiance)
    double reach;               // (from its middle) where it gives next to nothing
    double focus = 0;           // (ours) a beam: its light times the cosine off its front to this power (0: none)
    int anim = -1;              // (ours) an animated lamp's number (its own patches, switched on and off), -1: in the lightmap
    double lift = 0;            // (ours) its shadow rays start this far off the face: a lamp low over a bumpy road (a floodlight)
    bool live = false;          // (ours) lit by the renderer, with a shadow map of its own: only its light off what is round goes in the lightmap
};

// (ours) A see-through material's solid texels (its first frame), for the faces drawn with holes
// (trees, railings, signs): they cast shadows where they are solid. Per material; none (w 0):
// not one (those faces cast none).
struct BakeCutout {
    int w = 0, h = 0;
    std::vector<uint8_t> solid;  // w * h, row by row: 1 solid, 0 a hole
};
class MaterialLibrary;
std::vector<BakeCutout> bake_cutouts(const MaterialLibrary& lib);

struct LightBake {
    static constexpr int kVersion = 3;
    int width = 0, height = 0;  // the lightmap's texels
    // per texel: the lamps' light (irradiance over pi), how much of the sky it sees (0..1); as
    // half floats
    std::vector<uint16_t> texels;
    // per triangle, kChartFloats: its patch's corner (world) xyz, its x in the lightmap; the
    // patch's first way (world, per texel) xyz, its y; its second way xyz, its width + 4096 *
    // its height (0: none)
    static constexpr int kChartFloats = 12;
    std::vector<float> charts;
    // (ours) the animated lamps' light, each on its own (with its shadows; its colour 1): patches as
    // the lightmap's, kept in an atlas of one channel (half floats), only where it reaches. Per
    // triangle two ints: its first entry, how many; per entry four: the lamp, the patch's x and y
    // in the atlas, 0
    int patch_width = 0, patch_height = 0;
    std::vector<uint16_t> patch_texels;
    std::vector<int32_t> patch_index, patch_list;
    uint64_t key = 0;
    float texel = 0;  // a texel's side (world; the finest)
    float seconds[3]{};  // (how long it took: the rays' hierarchy; the lamps and the sky; the bounce)
};

// What the bake depends on (the mesh's triangles and the lamps), for the files kept on disk.
uint64_t light_bake_key(const TrackMesh& mesh, const std::vector<BakeLamp>& lamps, const std::vector<BakeCutout>* cutouts = nullptr);
// (ours) The threads a bake takes at most: all the computer's processors but one (the rest of the
// system kept going), one on a computer with one.
int bake_threads_most();
// threads <= 0: bake_threads_most(). cancel: polled (false returned when set). progress: set
// to how far it is (0..1000). busy: at most this many threads at work at once (read as it goes:
// the bake can be made to give way to the game; <= 0 or none: all of them).
bool bake_lights(const TrackMesh& mesh, const std::vector<BakeLamp>& lamps, LightBake& out, int threads = 0,
                 const std::atomic<bool>* cancel = nullptr, std::atomic<int>* progress = nullptr, const std::atomic<int>* busy = nullptr,
                 const std::vector<BakeCutout>* cutouts = nullptr);
bool save_light_bake(const LightBake& b, const std::string& path);
bool load_light_bake(LightBake& b, const std::string& path, uint64_t key);

float half_to_float(uint16_t h);
uint16_t float_to_half(float f);

} // namespace scr
