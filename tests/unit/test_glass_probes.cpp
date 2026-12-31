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

TEST_CASE("glass probes: driving by, a window's own fine probe is there before it shows") {
    std::vector<std::array<float, 6>> glass;
    for (int i = 0; i < 400; ++i) {
        glass.push_back({float(i) * 700.0f, 500, 2500, 0, 0, -1});
        glass.push_back({float(i) * 700.0f, 500, -2500, 0, 0, 1});
    }
    GlassStream stream;
    CHECK(!stream.on());
    stream.start(group_glass_probes(glass, GlassStream::kReach), 40);
    REQUIRE(stream.on());
    REQUIRE(stream.fine() > 100);
    std::vector<int> at(40, -1);  // (what is drawn in each place)
    size_t most = 0;
    bool own = true, once = true;
    for (int frame = 0; frame < 600; ++frame) {
        const float x = float(frame) * 300.0f;  // (some 300 km/h at 60 pictures a second)
        const auto& loads = stream.update(x, 1500, 0);
        if (frame > 5) most = std::max(most, loads.size());
        for (const auto& l : loads) {
            REQUIRE(l.place < at.size());
            at[l.place] = int(l.probe);
        }
        if (frame <= 5) continue;
        for (const auto& g : glass) {
            if (std::hypot(g[0] - x, g[1] - 1500.0f, g[2]) > stream.to()) continue;
            size_t nearest = 0, held = 0;
            float bn = 1e9f, bh = 1e9f;
            for (size_t i = 0; i < stream.fine(); ++i) {
                const float d = to_probe(g, {stream.probe(i)});
                if (d < bn) bn = d, nearest = i;
                if (d < bh && std::find(at.begin(), at.end(), int(i)) != at.end()) bh = d, held = i;
            }
            own = own && nearest == held;
            once = once && bn < GlassStream::kOwn;
        }
    }
    CHECK(own);
    CHECK(once);
    CHECK(most <= 2);
    CHECK(stream.to() > 5000.0f);
    stream.stop();
    CHECK(!stream.on());
    CHECK(stream.update(0, 0, 0).empty());
}
