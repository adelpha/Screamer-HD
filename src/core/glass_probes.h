#pragma once

// (ours) The probes the scenery's glass reflects from (SceneSink::begin_probes): cubes of the track, each in
// front of a group of windows. Every window has its own for good, chosen here once: the choice does not
// depend on the camera, so that no reflection changes, fades or is missing as it moves.

#include <array>
#include <cstddef>
#include <span>
#include <vector>

namespace scr {

struct GlassProbes {
    std::vector<std::array<float, 6>> at;  // where, and the way it looks out
    std::vector<int> of;                   // per triangle of glass: its probe
    float reach = 0;                       // how near each other the windows of one are
};

// glass: the middles of the triangles (of the whole face, for one of two) and the ways they look out
// (SceneSink::glass_points). At most `most` probes, the groups as small as that allows, 2000 at the least.
GlassProbes group_glass_probes(std::span<const std::array<float, 6>> glass, size_t most);

// For windows that moved a little (the track being edited): each one's nearest of the probes there are that
// looks out nearly its way, or the nearest of all.
std::vector<int> nearest_glass_probes(std::span<const std::array<float, 6>> glass, std::span<const std::array<float, 6>> at);

}  // namespace scr
