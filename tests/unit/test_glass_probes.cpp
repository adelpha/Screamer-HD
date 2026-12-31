#include "testing.h"

#include "core/glass_probes.h"
#include "core/track.h"

#include <algorithm>
#include <cmath>

using namespace scr;

namespace {
// How far a window is from the nearest probe that looks out nearly the same way.
float to_probe(const std::array<float, 6>& g, const std::vector<std::array<float, 6>>& probes) {
    float best = 1e9f;
    for (const auto& p : probes) {
        if (p[3] * g[3] + p[4] * g[4] + p[5] * g[5] <= 0.6f) continue;
        best = std::min(best, std::hypot(p[0] - g[0], p[1] - g[1], p[2] - g[2]));
    }
    return best;
}
}  // namespace

// A long street of windows on both sides of the road, and as many more far away from it.
TEST_CASE("glass probes: no more than there is room for, near the windows by the road") {
    std::vector<TrackSection> road(200);
    for (size_t i = 0; i < road.size(); ++i) road[i].x = int(i) * 1000;
    std::vector<std::array<float, 6>> near, far, all;
    for (int i = 0; i < 100; ++i) {
        const float x = float(i) * 2000.0f;
        near.push_back({x, 500, 2500, 0, 0, -1});
        near.push_back({x, 500, -2500, 0, 0, 1});
        far.push_back({x, 500, 50000, 0, 0, -1});
        far.push_back({x, 500, -50000, 0, 0, 1});
    }
    all = near;
    all.insert(all.end(), far.begin(), far.end());
    const auto probes = place_glass_probes(all, road, 60);
    CHECK(probes.size() == 60);
    CHECK(place_glass_probes(all, road, 60) == probes);  // (the same every time)
    float worst = 0;
    for (const auto& g : near) worst = std::max(worst, to_probe(g, probes));
    CHECK(worst < 9000.0f);
    size_t by_road = 0;
    for (const auto& p : probes) by_road += std::fabs(p[2]) < 2500.0f;
    CHECK(by_road >= 40);
}

TEST_CASE("glass probes: one is in front of its window, and none is wasted") {
    const std::vector<TrackSection> road(1);
    const std::vector<std::array<float, 6>> two = {{0, 0, 0, 1, 0, 0}, {300, 0, 0, 1, 0, 0}, {0, 0, 0, -1, 0, 0}};
    const auto probes = place_glass_probes(two, road, 10);
    CHECK(probes.size() == 2);
    for (const auto& p : probes) CHECK(std::fabs(p[0] - p[3] * 700.0f) < 301.0f);
    CHECK(place_glass_probes({}, road, 10).empty());
    CHECK(place_glass_probes(two, road, 0).empty());
}
