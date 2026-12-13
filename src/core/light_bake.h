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
};

struct LightBake {
    static constexpr int kVersion = 1;
    int width = 0, height = 0;  // the lightmap's texels
    // per texel: the lamps' light (irradiance over pi), how much of the sky it sees (0..1); as
    // half floats
    std::vector<uint16_t> texels;
    // per triangle, kChartFloats: its patch's corner (world) xyz, its x in the lightmap; the
    // patch's first way (world, per texel) xyz, its y; its second way xyz, its width + 4096 *
    // its height (0: none)
    static constexpr int kChartFloats = 12;
    std::vector<float> charts;
    uint64_t key = 0;
    float texel = 0;  // a texel's side (world; the finest)
    float seconds[3]{};  // (how long it took: the rays' hierarchy; the lamps and the sky; the bounce)
};

// What the bake depends on (the mesh's triangles and the lamps), for the files kept on disk.
uint64_t light_bake_key(const TrackMesh& mesh, const std::vector<BakeLamp>& lamps);
// threads <= 0: one per hardware thread. cancel: polled (false returned when set).
bool bake_lights(const TrackMesh& mesh, const std::vector<BakeLamp>& lamps, LightBake& out, int threads = 0,
                 const std::atomic<bool>* cancel = nullptr);
bool save_light_bake(const LightBake& b, const std::string& path);
bool load_light_bake(LightBake& b, const std::string& path, uint64_t key);

float half_to_float(uint16_t h);
uint16_t float_to_half(float f);

} // namespace scr
