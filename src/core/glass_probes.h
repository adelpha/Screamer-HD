#pragma once

// (ours) Where the reflections' probes for the scenery's windows go (SceneSink::kGlassProbes), on tracks
// with more windows than there can be probes for (MAP1, MAP3, MAP4 with gloss maps).

#include <array>
#include <cstddef>
#include <span>
#include <vector>

namespace scr {

struct TrackSection;

// glass: the middles of the triangles with glass and the ways they look out (SceneSink::glass_points).
// At most `most` places in front of windows, and the way each looks out, chosen one after the other: each
// time the one that brings the windows nearest to a probe, those one drives close by counting the most.
// A window takes the nearest probe that looks out nearly the same way (as kTrackVs in video/gl_scene.cpp).
std::vector<std::array<float, 6>> place_glass_probes(std::span<const std::array<float, 6>> glass,
                                                     std::span<const TrackSection> road, size_t most);

}  // namespace scr
