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
        const float dx = at.x + at.nx * kInFront - s.x, dy = (at.y + at.ny * kInFront - s.y) * GlassStream::kHeight, dz = at.z + at.nz * kInFront - s.z;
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

std::vector<std::array<float, 6>> group_glass_probes(std::span<const std::array<float, 6>> glass, float reach) {
    struct Group {
        std::array<float, 3> mid{}, out{};
        std::vector<size_t> members;
    };
    std::vector<Group> groups;
    for (size_t k = 0; k < glass.size(); ++k) {
        const auto& g = glass[k];
        Group* best = nullptr;
        float bd = reach * reach;
        for (Group& q : groups) {
            const float dx = g[0] - q.mid[0], dy = g[1] - q.mid[1], dz = g[2] - q.mid[2], d = dx * dx + dy * dy + dz * dz;
            if (d < bd && g[3] * q.out[0] + g[4] * q.out[1] + g[5] * q.out[2] > 0.8f) {
                bd = d;
                best = &q;
            }
        }
        if (!best) {
            groups.push_back({{g[0], g[1], g[2]}, {g[3], g[4], g[5]}, {}});
            best = &groups.back();
        }
        best->members.push_back(k);
    }
    std::vector<std::array<float, 6>> out;
    for (const Group& q : groups) {
        std::array<float, 6> a{};
        for (const size_t k : q.members)
            for (size_t c = 0; c < 6; ++c) a[c] += glass[k][c] / float(q.members.size());
        const float len = std::max(1e-3f, std::sqrt(a[3] * a[3] + a[4] * a[4] + a[5] * a[5]));
        for (size_t c = 3; c < 6; ++c) a[c] /= len;
        // (in front of all of it, and of what stands out between the panes)
        float front = 0;
        for (const size_t k : q.members)
            front = std::max(front, (glass[k][0] - a[0]) * a[3] + (glass[k][1] - a[1]) * a[4] + (glass[k][2] - a[2]) * a[5]);
        for (size_t c = 0; c < 3; ++c) a[c] += a[c + 3] * (front + 700.0f);
        out.push_back(a);
    }
    return out;
}

void GlassStream::start(std::vector<std::array<float, 6>> fine, size_t places) {
    fine_ = std::move(fine);
    held_.assign(places, -1);
    place_.assign(fine_.size(), -1);
    loads_.clear();
    to_ = 0;
}

const std::vector<GlassStream::Load>& GlassStream::update(float x, float y, float z) {
    loads_.clear();
    if (!on()) return loads_;
    near_.clear();
    for (size_t i = 0; i < fine_.size(); ++i) {
        const float dx = fine_[i][0] - x, dy = fine_[i][1] - y, dz = fine_[i][2] - z;
        near_.push_back({dx * dx + dy * dy + dz * dz, int(i)});
    }
    std::sort(near_.begin(), near_.end());
    // (as far as every window's own probe has a place, and no farther)
    const float all = near_.size() > held_.size() ? std::sqrt(near_[held_.size()].first) : kFarthest + kOwn;
    to_ = std::clamp(all - kOwn, 0.0f, kFarthest);
    const size_t keep = std::min(near_.size(), held_.size());
    std::vector<uint8_t> wanted(fine_.size(), 0);
    for (size_t k = 0; k < keep; ++k) wanted[size_t(near_[k].second)] = 1;
    // (up to 2 a picture ahead of the car, up to 12 when some are missing that would show)
    size_t place = 0;
    for (size_t k = 0; k < keep; ++k) {
        const size_t i = size_t(near_[k].second);
        if (place_[i] >= 0) continue;
        const float d = std::sqrt(near_[k].first);
        if (loads_.size() >= (d < to_ + kOwn ? size_t(12) : size_t(2))) break;
        while (place < held_.size() && held_[place] >= 0 && wanted[size_t(held_[place])]) ++place;
        if (place >= held_.size()) break;
        if (held_[place] >= 0) place_[size_t(held_[place])] = -1;
        held_[place] = int(i);
        place_[i] = int(place);
        loads_.push_back({place, i});
    }
    return loads_;
}

}  // namespace scr
