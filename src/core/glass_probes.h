#pragma once

// (ours) Where the reflections' probes for the scenery's windows go (SceneSink::kGlassProbes), on tracks
// with more windows than there can be probes for (MAP1, MAP3, MAP4 with gloss maps).

#include <array>
#include <cstddef>
#include <span>
#include <utility>
#include <vector>

namespace scr {

struct TrackSection;

// glass: the middles of the triangles with glass and the ways they look out (SceneSink::glass_points).
// At most `most` places in front of windows, and the way each looks out, chosen one after the other: each
// time the one that brings the windows nearest to a probe, those one drives close by counting the most.
// A window takes the nearest probe that looks out nearly the same way (as kTrackVs in video/gl_scene.cpp).
std::vector<std::array<float, 6>> place_glass_probes(std::span<const std::array<float, 6>> glass,
                                                     std::span<const TrackSection> road, size_t most);

// Windows within `reach` of each other that look nearly the same way share a probe, in front of all of them.
std::vector<std::array<float, 6>> group_glass_probes(std::span<const std::array<float, 6>> glass, float reach);

// Fine probes (group_glass_probes) for a whole track are too many to keep: this keeps the ones near the
// camera, in a fixed number of places. Over them lie coarse ones for the whole track (place_glass_probes),
// and a window goes from the one to the other with its distance (`from`, `to`). A window's own fine
// probe is there before it shows, so that none is seen to change.
class GlassStream {
public:
    static constexpr float kReach = 2000.0f, kFarthest = 14000.0f;
    // No window is farther than this from the fine probe it takes (as in kTrackVs in video/gl_scene.cpp).
    static constexpr float kOwn = 3500.0f;
    // Height counts this many times for the coarse ones: from the street, a tower's upper windows would show
    // the street. One with none near its height is as painted.
    static constexpr float kHeight = 4.0f;
    void start(std::vector<std::array<float, 6>> fine, size_t places);
    void stop() { start({}, 0); }
    bool on() const { return !fine_.empty() && !held_.empty(); }
    size_t fine() const { return fine_.size(); }
    struct Load {
        size_t place, probe;
    };
    // The probes to draw for this picture, nearest first: few while driving, more after a cut.
    const std::vector<Load>& update(float x, float y, float z);
    const std::array<float, 6>& probe(size_t i) const { return fine_[i]; }
    // The windows' distances from the camera between which the fine probes fade out.
    float from() const { return to_ * 0.65f; }
    float to() const { return to_; }

private:
    std::vector<std::array<float, 6>> fine_;
    std::vector<int> held_;     // per place: the probe there, -1 none
    std::vector<int> place_;    // per probe: its place, -1 none
    std::vector<std::pair<float, int>> near_;
    std::vector<Load> loads_;
    float to_ = 0;
};

}  // namespace scr
