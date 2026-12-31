#include "testing.h"

#include "core/glass_probes.h"

#include <algorithm>
#include <cmath>

using namespace scr;

// A street of windows on both sides, and a tower.
TEST_CASE("glass probes: every window has one near by, in front of it") {
    std::vector<std::array<float, 6>> glass;
    for (int i = 0; i < 100; ++i) {
        glass.push_back({float(i) * 700.0f, 500, 2500, 0, 0, -1});
        glass.push_back({float(i) * 700.0f, 500, -2500, 0, 0, 1});
        glass.push_back({5000, float(i) * 200.0f, 9000 + float(i % 3) * 50.0f, 0, 0, -1});
    }
    const GlassProbes p = group_glass_probes(glass, 2048);
    CHECK(p.reach == 2000.0f);
    REQUIRE(p.of.size() == glass.size());
    bool near = true, front = true, same = true;
    for (size_t k = 0; k < glass.size(); ++k) {
        REQUIRE(p.of[k] >= 0);
        REQUIRE(size_t(p.of[k]) < p.at.size());
        const auto &g = glass[k], &q = p.at[size_t(p.of[k])];
        near = near && std::hypot(g[0] - q[0], g[1] - q[1], g[2] - q[2]) < 3500.0f;
        front = front && (q[0] - g[0]) * g[3] + (q[1] - g[1]) * g[4] + (q[2] - g[2]) * g[5] > 600.0f;
        same = same && g[3] * q[3] + g[4] * q[4] + g[5] * q[5] > 0.8f;
    }
    CHECK(near);
    CHECK(front);
    CHECK(same);
}

TEST_CASE("glass probes: no more than there is room for") {
    std::vector<std::array<float, 6>> glass;
    for (int i = 0; i < 500; ++i) glass.push_back({float(i) * 3000.0f, 0, 0, 0, 0, i % 2 ? 1.0f : -1.0f});
    for (const size_t most : {size_t(1), size_t(2), size_t(20), size_t(128)}) {
        const GlassProbes p = group_glass_probes(glass, most);
        CHECK(!p.at.empty());
        CHECK(p.at.size() <= most);
        CHECK(*std::max_element(p.of.begin(), p.of.end()) < int(p.at.size()));
    }
    CHECK(group_glass_probes({}, 10).at.empty());
    CHECK(group_glass_probes(glass, 0).at.empty());
}

TEST_CASE("glass probes: while windows are moved about, each keeps the nearest that looks its way") {
    std::vector<std::array<float, 6>> glass;
    for (int i = 0; i < 60; ++i) glass.push_back({float(i / 2) * 9000.0f, 500, 0, 0, 0, i % 2 ? 1.0f : -1.0f});
    const GlassProbes p = group_glass_probes(glass, 2048);
    CHECK(nearest_glass_probes(glass, p.at) == p.of);
    for (auto& g : glass) g[0] += 300.0f, g[1] -= 100.0f;
    CHECK(nearest_glass_probes(glass, p.at) == p.of);
    glass.push_back({0, 0, 0, 0, 1, 0});  // (a new one that looks another way: one all the same)
    const auto more = nearest_glass_probes(glass, p.at);
    REQUIRE(more.size() == glass.size());
    CHECK(size_t(more.back()) < p.at.size());
}
