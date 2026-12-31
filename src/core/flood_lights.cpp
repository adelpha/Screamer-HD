#include "core/flood_lights.h"

#include "core/config_text.h"
#include "core/track_mesh.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <sstream>

namespace scr {

namespace {

bool normalize(float v[3]) {
    const float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (!(l > 1e-6f)) return false;
    for (int i = 0; i < 3; ++i) v[i] /= l;
    return true;
}

void cross(const float a[3], const float b[3], float out[3]) {
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

} // namespace

std::vector<FloodLight> parse_flood_lights(std::istream& in, int* bad) {
    std::vector<FloodLight> out;
    int wrong = 0;
    for (std::string line; std::getline(in, line);) {
        line = strip_comment(line);
        std::istringstream words(line);
        FloodLight l;
        if (!(words >> l.track)) continue;  // (blank)
        bool ok = static_cast<bool>(words >> l.pos[0] >> l.pos[1] >> l.pos[2]);
        if (ok) {
            // ("aim" before the way, if wanted)
            std::string w;
            const auto at = words.tellg();
            if (words >> w && w != "aim") {
                words.clear();
                words.seekg(at);
            }
            ok = static_cast<bool>(words >> l.aim[0] >> l.aim[1] >> l.aim[2] >> l.rgb[0] >> l.rgb[1] >> l.rgb[2] >> l.strength >> l.cone);
        }
        if (!ok || !normalize(l.aim)) {
            ++wrong;
            continue;
        }
        for (float& c : l.rgb) c = std::clamp(c, 0.0f, 255.0f);
        l.strength = std::clamp(l.strength, 0.0f, 1000.0f);
        l.cone = std::clamp(l.cone, 5.0f, 170.0f);
        float to[3]{};
        int count = 1;
        for (std::string kind; ok && words >> kind;) {
            if (kind == "row") ok = static_cast<bool>(words >> l.row);
            else if (kind == "size") ok = static_cast<bool>(words >> l.size) && l.size >= 10.0f && l.size <= 5000.0f;
            else if (kind == "to") ok = static_cast<bool>(words >> to[0] >> to[1] >> to[2] >> count) && count >= 1 && count <= 1000;
            else ok = false;
        }
        if (!ok) {
            ++wrong;
            continue;
        }
        for (char& c : l.track) c = char(std::toupper(static_cast<unsigned char>(c)));
        if (count == 1) {
            out.push_back(l);
            continue;
        }
        for (int i = 0; i < count; ++i) {
            FloodLight k = l;
            const float t = float(i) / float(count - 1);
            for (int c = 0; c < 3; ++c) k.pos[c] = l.pos[c] + (to[c] - l.pos[c]) * t;
            out.push_back(k);
        }
    }
    if (bad) *bad = wrong;
    return out;
}

std::string format_flood_light(const FloodLight& l) {
    char buf[256];
    std::snprintf(buf, sizeof buf, "%s %.0f %.0f %.0f aim %.3f %.3f %.3f %.0f %.0f %.0f %g %g", l.track.c_str(), double(l.pos[0]), double(l.pos[1]), double(l.pos[2]),
                  double(l.aim[0]), double(l.aim[1]), double(l.aim[2]), double(l.rgb[0]), double(l.rgb[1]), double(l.rgb[2]), double(l.strength), double(l.cone));
    std::string s = buf;
    if (l.row >= 0) s += " row " + std::to_string(l.row);
    if (l.size != kFloodDisc) {
        std::snprintf(buf, sizeof buf, " size %g", double(l.size));
        s += buf;
    }
    return s;
}

std::string flood_lights_text(const std::string& old_text, const std::vector<FloodLight>& lights) {
    std::map<std::string, int> left;  // (as lines: how many of each are still to write)
    for (const FloodLight& l : lights) ++left[format_flood_light(l)];
    std::string out;
    std::istringstream in(strip_comments(old_text));
    for (std::string line; std::getline(in, line);) {
        std::istringstream one(line);
        int bad = 0;
        const std::vector<FloodLight> its = parse_flood_lights(one, &bad);
        if (its.empty() && !bad) continue;  // (blank)
        std::map<std::string, int> want;
        for (const FloodLight& l : its) ++want[format_flood_light(l)];
        if (!std::all_of(want.begin(), want.end(), [&](const auto& w) {
                const auto it = left.find(w.first);
                return it != left.end() && it->second >= w.second;
            }))
            continue;
        for (const auto& [l, n] : want) left[l] -= n;
        out += line + '\n';
    }
    // (the last of those alike are the ones left)
    std::vector<std::string> rest;
    for (size_t i = lights.size(); i-- > 0;) {
        const std::string l = format_flood_light(lights[i]);
        if (int& n = left[l]; n > 0) --n, rest.push_back(l);
    }
    for (size_t i = rest.size(); i-- > 0;) out += rest[i] + '\n';
    return out;
}

std::vector<FloodLight> flood_lights_of(const std::vector<FloodLight>& all, const std::string& track) {
    std::vector<FloodLight> out;
    for (const FloodLight& l : all)
        if (l.track == track) out.push_back(l);
    return out;
}

void add_flood_rig(const std::vector<FloodLight>& lights, TrackMesh& mesh, const FloodPicture& picture) {
    mesh.floods.clear();
    mesh.rig = {};
    if (lights.empty()) return;
    for (const FloodLight& l : lights) {
        mesh.floods.insert(mesh.floods.end(), {l.pos[0], l.pos[1], l.pos[2], l.aim[0], l.aim[1], l.aim[2], l.rgb[0], l.rgb[1], l.rgb[2], l.strength, l.cone, float(l.row), l.size});
    }
    // (one part of its own: where the world's origin is, turned no way)
    const float part_number = float(mesh.parts.size() / (size_t(TrackMesh::kPartTexels) * 4));
    mesh.parts.insert(mesh.parts.end(), {0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0});
    mesh.rig.first = uint32_t(mesh.tri_count());
    const auto tri = [&](const float a[3], const float b[3], const float c[3], const float out[3], int bits, float color) {
        float t[TrackMesh::kTriTexels * 4]{};
        for (int i = 0; i < 3; ++i) {
            t[i] = std::round(a[i]);
            t[4 + i] = std::round(b[i]);
            t[8 + i] = std::round(c[i]);
            t[16 + i] = -out[i];  // (the face's normal: into it, as the track's)
        }
        t[15] = float(bits);
        t[19] = part_number;
        t[20] = -1.0f;      // no material
        t[21] = 65535.0f;   // in every draw list
        t[22] = 0.0f;
        t[23] = 0.0f;
        t[24] = 0.0f;       // no depth bias
        t[25] = 1e30f;      // no flat ground
        t[26] = color;
        t[27] = -1.0f;
        for (int i = 0; i < 3; ++i) t[28 + i] = t[i];
        mesh.tris.insert(mesh.tris.end(), t, t + TrackMesh::kTriTexels * 4);
    };
    if (picture.width > 0 && picture.height > 0) {
        for (const FloodLight& l : lights) {
            // along its row: from the first of it to the last (alone: across the way it shines)
            float along[3]{}, far_off = 0, next = 1e30f;
            const FloodLight *from = &l, *to = &l;
            for (const FloodLight& a : lights)
                for (const FloodLight& b : lights) {
                    if (l.row < 0 || a.row != l.row || b.row != l.row) continue;
                    float d2 = 0;
                    for (int c = 0; c < 3; ++c) d2 += (a.pos[c] - b.pos[c]) * (a.pos[c] - b.pos[c]);
                    if (d2 > far_off) far_off = d2, from = &a, to = &b;
                    if (&a == &l && d2 > 1.0f) next = std::min(next, std::sqrt(d2));
                }
            float dot = 0;
            for (int c = 0; c < 3; ++c) along[c] = to->pos[c] - from->pos[c], dot += along[c] * l.aim[c];
            for (int c = 0; c < 3; ++c) along[c] -= l.aim[c] * dot;
            const float up[3] = {0, 1, 0}, side[3] = {1, 0, 0};
            if (!normalize(along)) {
                cross(l.aim, std::fabs(l.aim[1]) < 0.99f ? up : side, along);
                normalize(along);
            }
            float high[3];
            cross(along, l.aim, high);
            normalize(high);
            if (high[1] < 0)
                for (float& c : high) c = -c;
            // (to the right, for one who looks at its front)
            cross(l.aim, high, along);
            normalize(along);
            const float w = std::min(l.size * kFloodPicture, next), h = w * float(picture.height) / float(picture.width);
            for (int face = 0; face < 2; ++face) {
                float k[4][3], out[3];  // (top left, top right, bottom right, bottom left)
                for (int c = 0; c < 3; ++c) {
                    out[c] = face ? -l.aim[c] : l.aim[c];
                    for (int i = 0; i < 4; ++i) k[i][c] = l.pos[c] + along[c] * (i == 1 || i == 2 ? w : -w) * 0.5f + high[c] * (i < 2 ? h : -h) * 0.5f;
                }
                const float pw = float(picture.width), ph = float(picture.height);
                const float uv[4][2] = {{0, 0}, {pw, 0}, {pw, ph}, {0, ph}};
                for (int half = 0; half < 2; ++half) {
                    const int a = 0, b = 1 + half, c = 2 + half;
                    // (detail::FillMode::Transparent: its clear texels cut out)
                    tri(k[a], k[b], k[c], out, 1 | TrackMesh::kTexels | TrackMesh::kClampUv, 0.0f);
                    float* t = mesh.tris.data() + mesh.tris.size() - size_t(TrackMesh::kTriTexels) * 4;
                    t[3] = uv[a][0], t[7] = uv[a][1];
                    t[11] = uv[b][0], t[12] = uv[b][1];
                    t[13] = uv[c][0], t[14] = uv[c][1];
                    t[20] = float(face ? picture.back : picture.front);
                    t[22] = -1.0f;  // (no animation of its own)
                    t[23] = 1.0f;   // (one frame)
                    t[27] = 0.0f;
                }
            }
        }
        mesh.rig.count = uint32_t(mesh.tri_count()) - mesh.rig.first;
        return;
    }
    const auto packed = [](float r, float g, float b) { return float(int(r) << 16 | int(g) << 8 | int(b)); };
    const int flat = 2 | TrackMesh::kRgbFlat;  // (detail::FillMode::Flat)
    const float bar_color = packed(58, 60, 64);
    // the bars: along each row, from before its first lamp to past its last, just over them
    std::map<int, std::vector<const FloodLight*>> rows;
    for (const FloodLight& l : lights)
        if (l.row >= 0) rows[l.row].push_back(&l);
    for (auto& [row, ls] : rows) {
        float u[3] = {1, 0, 0};
        if (ls.size() > 1) {
            for (int c = 0; c < 3; ++c) u[c] = ls.back()->pos[c] - ls.front()->pos[c];
            if (!normalize(u)) u[0] = 1, u[1] = u[2] = 0;
        } else {
            // (one lamp: across the way it shines)
            const float up[3] = {0, 1, 0};
            cross(ls[0]->aim, up, u);
            if (!normalize(u)) u[0] = 1, u[1] = u[2] = 0;
        }
        // (in order along it)
        std::sort(ls.begin(), ls.end(), [&](const FloodLight* a, const FloodLight* b) {
            return a->pos[0] * u[0] + a->pos[1] * u[1] + a->pos[2] * u[2] < b->pos[0] * u[0] + b->pos[1] * u[1] + b->pos[2] * u[2];
        });
        float v[3], w[3];
        const float up[3] = {0, 1, 0};
        cross(up, u, v);
        if (!normalize(v)) v[0] = 0, v[1] = 0, v[2] = 1;
        cross(u, v, w);  // (about up)
        normalize(w);
        if (w[1] < 0)
            for (float& c : w) c = -c;
        float widest = 0;
        for (const FloodLight* l : ls) widest = std::max(widest, l->size);
        const float h = std::max(kFloodBar, widest * 0.85f) * 0.5f;
        float p0[3], p1[3];
        for (int c = 0; c < 3; ++c) {
            p0[c] = ls.front()->pos[c] - u[c] * (kFloodBarPast + widest * 0.5f) + w[c] * (h + 4.0f);
            p1[c] = ls.back()->pos[c] + u[c] * (kFloodBarPast + widest * 0.5f) + w[c] * (h + 4.0f);
        }
        // the box's eight corners: (end, side, top)
        float k[8][3];
        for (int i = 0; i < 8; ++i) {
            const float* e = (i & 1) ? p1 : p0;
            const float sv = (i & 2) ? h : -h, sw = (i & 4) ? h : -h;
            for (int c = 0; c < 3; ++c) k[i][c] = e[c] + v[c] * sv + w[c] * sw;
        }
        const auto quad = [&](int a, int b, int c, int d, const float* out, float sign) {
            float o[3] = {out[0] * sign, out[1] * sign, out[2] * sign};
            tri(k[a], k[b], k[c], o, flat, bar_color);
            tri(k[a], k[c], k[d], o, flat, bar_color);
        };
        quad(0, 2, 6, 4, u, -1.0f);  // the ends
        quad(1, 3, 7, 5, u, 1.0f);
        quad(0, 1, 5, 4, v, -1.0f);  // the sides
        quad(2, 3, 7, 6, v, 1.0f);
        quad(0, 1, 3, 2, w, -1.0f);  // under, over
        quad(4, 5, 7, 6, w, 1.0f);
    }
    // the discs: facing where they shine, glowing in their light's colour
    constexpr int kSides = 16;
    for (const FloodLight& l : lights) {
        float a1[3], a2[3];
        const float up[3] = {0, 1, 0}, side[3] = {1, 0, 0};
        cross(l.aim, std::fabs(l.aim[1]) < 0.9f ? up : side, a1);
        normalize(a1);
        cross(l.aim, a1, a2);
        normalize(a2);
        const float r = l.size * 0.5f;
        const float m = std::max({l.rgb[0], l.rgb[1], l.rgb[2], 1.0f});
        // (as bright as it goes, in its colour)
        const float color = packed(l.rgb[0] * 255.0f / m, l.rgb[1] * 255.0f / m, l.rgb[2] * 255.0f / m);
        for (int i = 0; i < kSides; ++i) {
            const float t0 = 6.2831853f * float(i) / kSides, t1 = 6.2831853f * float(i + 1) / kSides;
            float b[3], c[3];
            for (int q = 0; q < 3; ++q) {
                b[q] = l.pos[q] + (a1[q] * std::cos(t0) + a2[q] * std::sin(t0)) * r;
                c[q] = l.pos[q] + (a1[q] * std::cos(t1) + a2[q] * std::sin(t1)) * r;
            }
            tri(l.pos, b, c, l.aim, flat | TrackMesh::kGlow, color);
        }
    }
    mesh.rig.count = uint32_t(mesh.tri_count()) - mesh.rig.first;
}

} // namespace scr
