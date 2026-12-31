#include "core/glass_probes.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

#include "core/track.h"

namespace scr {

std::vector<std::array<float, 6>> place_glass_probes(std::span<const std::array<float, 6>> glass,
                                                     std::span<const TrackSection> road, size_t most) {
    constexpr float kSame = 800.0f;       // windows this near each other, looking the same way, are one
    constexpr float kInFront = 700.0f;    // how far in front of its window a probe is
    constexpr float kFarthest = 40000.0f; // no probe within this: as painted (kTrackVs)
    constexpr float kNearEnough = 1000.0f, kNearRoad = 3000.0f;
    struct Site {
        float x, y, z, nx, ny, nz, weight;
    };
    std::vector<Site> sites;
    for (const auto& g : glass) {
        // (how near the road comes to its front: what is only seen from behind counts little)
        float d2 = 60000.0f * 60000.0f;
        for (const TrackSection& s : road) {
            const float dx = float(s.x) - g[0], dz = float(s.z) - g[2], q = dx * dx + dz * dz;
            if (q < d2 && dx * g[3] + dz * g[5] > 0.0f) d2 = q;
        }
        const float weight = 1.0f / std::max(std::sqrt(d2), kNearRoad);
        const auto same = std::find_if(sites.begin(), sites.end(), [&](const Site& s) {
            const float dx = s.x - g[0], dy = s.y - g[1], dz = s.z - g[2];
            return dx * dx + dy * dy + dz * dz < kSame * kSame && s.nx * g[3] + s.ny * g[4] + s.nz * g[5] > 0.9f;
        });
        if (same != sites.end()) same->weight += weight;
        else sites.push_back({g[0], g[1], g[2], g[3], g[4], g[5], weight});
    }
    const size_t n = sites.size();
    std::vector<float> now(n, kFarthest);  // each window's distance to its probe
    const auto distance = [&](const Site& at, const Site& s) {
        if (at.nx * s.nx + at.ny * s.ny + at.nz * s.nz <= 0.6f) return kFarthest;
        const float dx = at.x + at.nx * kInFront - s.x, dy = at.y + at.ny * kInFront - s.y, dz = at.z + at.nz * kInFront - s.z;
        const float q = dx * dx + dy * dy + dz * dz;
        return q >= kFarthest * kFarthest ? kFarthest : std::max(std::sqrt(q), kNearEnough);
    };
    // (what a place would gain only gets less as others are taken, so that most need no new look: a heap
    // of what each gained when last looked at)
    std::vector<std::pair<float, size_t>> heap;
    for (size_t i = 0; i < n; ++i) heap.push_back({std::numeric_limits<float>::max(), n - 1 - i});
    std::make_heap(heap.begin(), heap.end());
    std::vector<size_t> looked(n, size_t(-1));
    std::vector<std::array<float, 6>> out;
    while (out.size() < most && !heap.empty()) {
        std::pop_heap(heap.begin(), heap.end());
        auto [gain, i] = heap.back();
        heap.pop_back();
        const Site& at = sites[i];
        if (looked[i] != out.size()) {
            gain = 0;
            for (size_t k = 0; k < n; ++k) gain += std::max(0.0f, now[k] - distance(at, sites[k])) * sites[k].weight;
            looked[i] = out.size();
            heap.push_back({gain, i});
            std::push_heap(heap.begin(), heap.end());
            continue;
        }
        if (gain <= 0) break;
        for (size_t k = 0; k < n; ++k) now[k] = std::min(now[k], distance(at, sites[k]));
        out.push_back({at.x + at.nx * kInFront, at.y + at.ny * kInFront, at.z + at.nz * kInFront, at.nx, at.ny, at.nz});
    }
    return out;
}

}  // namespace scr
