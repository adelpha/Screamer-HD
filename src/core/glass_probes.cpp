#include "core/glass_probes.h"

#include <algorithm>
#include <cmath>

namespace scr {

GlassProbes group_glass_probes(std::span<const std::array<float, 6>> glass, size_t most) {
    GlassProbes out;
    if (glass.empty() || most == 0) return out;
    out.of.resize(glass.size());
    std::vector<size_t> first;  // per group: the window it began with
    for (out.reach = 2000.0f;; out.reach *= 1.1f) {
        first.clear();
        for (size_t k = 0; k < glass.size() && first.size() <= most; ++k) {
            const auto& g = glass[k];
            int best = -1;
            float bd = out.reach * out.reach;
            for (size_t i = 0; i < first.size(); ++i) {
                const auto& q = glass[first[i]];
                const float dx = g[0] - q[0], dy = g[1] - q[1], dz = g[2] - q[2], d = dx * dx + dy * dy + dz * dz;
                if (d < bd && g[3] * q[3] + g[4] * q[4] + g[5] * q[5] > 0.8f) {
                    bd = d;
                    best = int(i);
                }
            }
            if (best < 0) {
                best = int(first.size());
                first.push_back(k);
            }
            out.of[k] = best;
        }
        if (first.size() <= most) break;
        if (out.reach > 1e6f) {  // (fewer than there are ways to look: the last ones share)
            for (int& i : out.of) i = std::min(i, int(most) - 1);
            first.resize(most);
            break;
        }
    }
    const size_t n = first.size();
    out.at.assign(n, {});
    std::vector<float> members(n, 0.0f), front(n, 0.0f);
    for (const int i : out.of) members[size_t(i)] += 1.0f;
    for (size_t k = 0; k < glass.size(); ++k)
        for (size_t c = 0; c < 6; ++c) out.at[size_t(out.of[k])][c] += glass[k][c] / members[size_t(out.of[k])];
    for (auto& a : out.at) {
        const float len = std::max(1e-3f, std::sqrt(a[3] * a[3] + a[4] * a[4] + a[5] * a[5]));
        for (size_t c = 3; c < 6; ++c) a[c] /= len;
    }
    // (in front of all of it, and of what stands out between the panes)
    for (size_t k = 0; k < glass.size(); ++k) {
        const auto& a = out.at[size_t(out.of[k])];
        float& f = front[size_t(out.of[k])];
        f = std::max(f, (glass[k][0] - a[0]) * a[3] + (glass[k][1] - a[1]) * a[4] + (glass[k][2] - a[2]) * a[5]);
    }
    for (size_t i = 0; i < n; ++i)
        for (size_t c = 0; c < 3; ++c) out.at[i][c] += out.at[i][c + 3] * (front[i] + 700.0f);
    return out;
}

std::vector<int> nearest_glass_probes(std::span<const std::array<float, 6>> glass, std::span<const std::array<float, 6>> at) {
    std::vector<int> of;
    of.reserve(glass.size());
    for (const auto& g : glass) {
        int best = 0;
        float bd = 1e30f;
        for (size_t i = 0; i < at.size(); ++i) {
            const auto& q = at[i];
            const float dx = g[0] - q[0], dy = g[1] - q[1], dz = g[2] - q[2];
            const float d = (dx * dx + dy * dy + dz * dz) * (g[3] * q[3] + g[4] * q[4] + g[5] * q[5] > 0.8f ? 1.0f : 1e6f);
            if (d < bd) {
                bd = d;
                best = int(i);
            }
        }
        of.push_back(best);
    }
    return of;
}

}  // namespace scr
