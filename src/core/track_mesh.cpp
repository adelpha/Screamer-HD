#include "core/track_mesh.h"

#include "core/render3d.h"
#include "core/texture_pack.h"
#include "core/track_edit.h"

#include <algorithm>
#include <cmath>

namespace scr {
namespace {

Mat3 product(const Mat3& a, const Mat3& b) {
    Mat3 r;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) r.m[i][j] = a.m[i][0] * b.m[0][j] + a.m[i][1] * b.m[1][j] + a.m[i][2] * b.m[2][j];
    return r;
}

std::array<float, 3> turn(const Mat3& r, float x, float y, float z) {
    return {r.m[0][0] * x + r.m[0][1] * y + r.m[0][2] * z, r.m[1][0] * x + r.m[1][1] * y + r.m[1][2] * z, r.m[2][0] * x + r.m[2][1] * y + r.m[2][2] * z};
}

// as draw_polygon: what the face is filled with
detail::FillMode mode_of(const Material* m, bool has_texture) {
    using detail::FillMode;
    if (!m) return FillMode::Flat;
    switch (m->type >> 1) {
    case 4: return FillMode::Flat;
    case 6: return FillMode::Darken;
    case 7: return FillMode::Translucent;
    default: break;
    }
    if (!has_texture) return FillMode::Flat;
    return m->type >= 3 && m->type <= 7 ? FillMode::Transparent : FillMode::Textured;
}

} // namespace

bool mesh_face(const Model& m, const Part& part, const Face& f, const Material* mat) {
    if (m.car || !part.frames.empty() || f.count < 3 || f.count > 6) return false;
    const int kind = mat ? mat->type >> 1 : 4;
    if (kind == 6 || kind == 7) return false;
    if (kind == 5 && (part.flags & 0x2000) && part.vertex_normals.size() >= part.vertices.size()) return false;  // (reflection UVs, every frame)
    if (f.strip && f.count > 4) return false;
    for (size_t i = 0; i < f.count; ++i)
        if (f.vtx[i] >= part.vertices.size()) return false;
    return true;
}

bool pane_face(const Model& m, const Part& part, const Face& f, const Material* mat) {
    if (m.car || !part.frames.empty() || f.count < 3 || f.count > 6 || !mat || (mat->type >> 1) != 6) return false;
    for (size_t i = 0; i < f.count; ++i)
        if (f.vtx[i] >= part.vertices.size()) return false;
    return true;
}

bool light_cone_face(const Model& m, const Part& part, const Face& f, const Material* mat) {
    return !m.car && part.frames.empty() && f.count >= 3 && mat && mat->type == 14;
}

void build_track_mesh(const Track& t, const TrackMeshOptions& o, TrackMesh& mesh) {
    static uint64_t serials = 0;
    mesh.serial = ++serials;
    mesh.tris.clear();
    mesh.parts.clear();
    mesh.cones.clear();
    mesh.panes.clear();
    mesh.ranges.assign(t.placements.size(), {});
    mesh.pane_ranges.assign(t.placements.size(), {});
    mesh.left.assign(t.placements.size(), 0);
    static constexpr float kClassBias[5] = {0.0f, 6000.0f, 3200.0f, 24000.0f, 800.0f};  // (Renderer::draw_placement_range)
    const MaterialLibrary* lib = t.materials ? &*t.materials : nullptr;
    for (size_t pl = 0; pl < t.placements.size(); ++pl) {
        const Placement& p = t.placements[pl];
        if (p.object < 0 || size_t(p.object) >= t.objects.size()) continue;
        const int instead = o.pure_depth && pl < t.depth_object.size() ? t.depth_object[pl] : -1;
        const Model& m = instead >= 0 ? t.depth_objects[size_t(instead)] : t.objects[size_t(p.object)];
        mesh.ranges[pl].first = uint32_t(mesh.tri_count());
        mesh.pane_ranges[pl].first = uint32_t(mesh.pane_count());
        const bool seal_edges = p.slot == 0 || (m.has_strips && !o.seal_all);
        const bool road = p.slot == 0 || m.has_strips;  // (as Track's road: wherever it is listed)
        const bool sheet = o.pure_depth && ground_sheet(t, p);
        float bias = 0, flat_y = 1e30f;
        if (!o.pure_depth) {
            if (m.draw_class >= 1 && m.draw_class <= 4) bias = -kClassBias[m.draw_class];
            if (p.slot != 0 && m.flat) flat_y = float(p.y + m.flat_y);
        }
        const bool welds = (o.weld_joints || instead >= 0) && pl < t.welds.size();
        const Mat3 rot = placement_rotation(float(p.ax), float(p.ay), float(p.az));
        for (size_t pi = 0; pi < m.parts.size(); ++pi) {
            const Part& part = m.parts[pi];
            bool any = false;
            for (const Face& f : part.faces) {
                if (f.count < 3) continue;
                const Material* mat = lib ? lib->find(f.material) : nullptr;
                if (mesh_face(m, part, f, mat) || pane_face(m, part, f, mat)) any = true;
                else mesh.left[pl] = 1;
            }
            const bool placed = part.angles != std::array<int32_t, 3>{};
            const Mat3 r = placed ? product(rot, placement_rotation(float(part.angles[0]), float(part.angles[1]), float(part.angles[2]))) : rot;
            const auto off = turn(rot, float(part.offset[0]), float(part.offset[1]), float(part.offset[2]));
            // (ours) the light cones' lamps: at the middle of a cone's top edge (one for its two sides)
            for (const Face& f : part.faces) {
                if (!light_cone_face(m, part, f, lib ? lib->find(f.material) : nullptr)) continue;
                int top = -1, next = -1;
                for (size_t i = 0; i < f.count; ++i) {
                    if (f.vtx[i] >= part.vertices.size()) top = next = -2;
                    if (top == -2) break;
                    const int y = part.vertices[f.vtx[i]].y;
                    if (top < 0 || y > part.vertices[f.vtx[size_t(top)]].y) next = top, top = int(i);
                    else if (next < 0 || y > part.vertices[f.vtx[size_t(next)]].y) next = int(i);
                }
                if (top < 0 || next < 0) continue;
                const Vec3i16 &a = part.vertices[f.vtx[size_t(top)]], &b = part.vertices[f.vtx[size_t(next)]];
                auto mid = turn(r, (a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f, (a.z + b.z) * 0.5f);
                auto along = turn(r, float(b.x - a.x), float(b.y - a.y), float(b.z - a.z));
                const auto across = turn(r, float(f.normal[0]) / 16384.0f, float(f.normal[1]) / 16384.0f, float(f.normal[2]) / 16384.0f);
                const float len = std::sqrt(along[0] * along[0] + along[1] * along[1] + along[2] * along[2]);
                if (len < 1.0f) continue;
                const float at[3] = {float(p.x) + mid[0] + off[0], float(p.y) + mid[1] + off[1], float(p.z) + mid[2] + off[2]};
                bool seen = false;
                for (size_t k = 0; k < mesh.cones.size() && !seen; k += TrackMesh::kConeFloats)
                    seen = std::fabs(mesh.cones[k] - at[0]) + std::fabs(mesh.cones[k + 1] - at[1]) + std::fabs(mesh.cones[k + 2] - at[2]) < 50.0f;
                if (!seen) mesh.cones.insert(mesh.cones.end(), {at[0], at[1], at[2], across[0], across[1], across[2], along[0] / len, along[1] / len, along[2] / len});
            }
            if (!any) continue;
            std::vector<std::array<float, 3>> local(part.vertices.size());
            for (size_t i = 0; i < local.size(); ++i) local[i] = {float(part.vertices[i].x), float(part.vertices[i].y), float(part.vertices[i].z)};
            if (welds)
                for (const VertexShift& s : t.welds[pl])
                    if (s.part == pi && s.vertex < local.size()) {
                        local[s.vertex][0] += s.dx;
                        local[s.vertex][1] += s.dy;
                        local[s.vertex][2] += s.dz;
                    }
            // (from the placement's origin, whole numbers, so that the small numbers stay exact)
            std::vector<std::array<float, 3>> pos(local.size());
            for (size_t i = 0; i < pos.size(); ++i) {
                pos[i] = turn(r, local[i][0], local[i][1], local[i][2]);
                for (size_t k = 0; k < 3; ++k) pos[i][k] += off[k];
            }
            const float part_number = float(mesh.parts.size() / (size_t(TrackMesh::kPartTexels) * 4));
            const float origin[3] = {float(p.x), float(p.y), float(p.z)};
            mesh.parts.insert(mesh.parts.end(), {origin[0], origin[1], origin[2], 0});
            for (int c = 0; c < 3; ++c) mesh.parts.insert(mesh.parts.end(), {r.m[0][c], r.m[1][c], r.m[2][c], off[size_t(c)]});
            for (const Face& f : part.faces) {
                const Material* mat = lib ? lib->find(f.material) : nullptr;
                const bool pane = pane_face(m, part, f, mat);
                if (!pane && !mesh_face(m, part, f, mat)) continue;
                std::vector<float>& into = pane ? mesh.panes : mesh.tris;
                const bool has_texture = lib && mat && mat->width > 0 && mat->height > 0;
                const detail::FillMode mode = mode_of(mat, has_texture);
                const size_t n = f.count;
                float u[6]{}, v[6]{};
                bool clamp = has_texture && o.clamp_edges;
                for (size_t i = 0; i < n; ++i) {
                    if (mat && f.vtx[i] < part.uvs.size()) {
                        u[i] = uv_at(part, f.vtx[i], 0) * float(mat->width) / 256.0f;
                        v[i] = uv_at(part, f.vtx[i], 1) * float(mat->height) / 256.0f;
                    }
                    if (mat && !(u[i] >= 0 && u[i] <= float(mat->width) && v[i] >= 0 && v[i] <= float(mat->height))) clamp = false;
                }
                const auto nw = turn(r, float(f.normal[0]) / 16384.0f, float(f.normal[1]) / 16384.0f, float(f.normal[2]) / 16384.0f);
                // (ground lying on the road's height: under the road; not flat ceilings)
                const float face_bias = sheet && nw[1] < -0.7f ? -kPureFlatGroundBias : bias;
                const uint8_t open = o.seal_all ? 0xff : f.open_edges;
                const bool strip = f.strip && !o.seal_all;
                const float flat = float(mode == detail::FillMode::Flat && mat && (mat->type >> 1) == 4 ? f.color : mat ? mat->color : 15);
                const float frame = mat && (mat->type >> 1) == 5 ? float((int64_t(mat->frames) * p.reflection) >> 16) : -1.0f;
                for (size_t k = 1; k + 1 < n; ++k) {
                    const auto &a = pos[f.vtx[0]], &b = pos[f.vtx[k]], &c = pos[f.vtx[k + 1]];
                    const int seal = o.seal_all ? 7 : ((open >> k) & 1 ? 1 : 0) | (k + 2 == n && ((open >> (n - 1)) & 1) ? 2 : 0) | (k == 1 && (open & 1) ? 4 : 0);
                    int bits = int(mode) | seal << TrackMesh::kSealShift;
                    if (clamp) bits |= TrackMesh::kClampUv;
                    if (!o.seal_all) bits |= TrackMesh::kSealBehind;
                    if (o.textures) bits |= TrackMesh::kTexels;
                    if (seal_edges && !pane) bits |= TrackMesh::kSealEdges;
                    if (strip) bits |= TrackMesh::kStrip;
                    if (f.folded && o.folded) bits |= TrackMesh::kFolded;
                    if (o.pure_depth) bits |= TrackMesh::kPureDepth;
                    if (road && std::fabs(nw[1]) > 0.7f) bits |= TrackMesh::kRoad;
                    if (p.reflection != 0) bits |= TrackMesh::kSheltered;
                    if (f.up_lit) bits |= TrackMesh::kUpLit;
                    // (a fourth corner: the one this triangle leaves out)
                    const auto& d = n == 4 ? pos[f.vtx[k == 1 ? 3 : 1]] : a;
                    into.insert(into.end(),
                                     {a[0], a[1], a[2], u[0], b[0], b[1], b[2], v[0], c[0], c[1], c[2], u[k], v[k], u[k + 1], v[k + 1], float(bits), nw[0], nw[1], nw[2],
                                      part_number, mat && lib ? float(mat - lib->materials().data()) : -1.0f, o.face_lists ? float(f.lists) : 65535.0f, float(p.animation),
                                      float(mat ? mat->frames : 0), face_bias, flat_y, flat, frame, d[0], d[1], d[2], n == 4 ? (k == 1 ? 1.0f : 2.0f) : 0.0f});
                }
            }
        }
        mesh.ranges[pl].count = uint32_t(mesh.tri_count()) - mesh.ranges[pl].first;
        mesh.pane_ranges[pl].count = uint32_t(mesh.pane_count()) - mesh.pane_ranges[pl].first;
    }
    mesh.left_list.clear();
    for (size_t pl = 0; pl < mesh.left.size(); ++pl)
        if (mesh.left[pl]) mesh.left_list.push_back(uint32_t(pl));
}

bool object_face(const Part& part, const Face& f, const Material* mat) {
    if (f.count < 3 || f.count > 6) return false;
    const int kind = mat ? mat->type >> 1 : 4;
    if (kind == 6 || kind == 7) return false;
    for (size_t i = 0; i < f.count; ++i)
        if (f.vtx[i] >= part.vertices.size()) return false;
    return true;
}

uint64_t object_check(const Model& m) {
    // (a model's address can come round again: enough of it to tell one from another)
    uint64_t h = 1469598103934665603ull;
    const auto mix = [&](uint64_t v) { h = (h ^ v) * 1099511628211ull; };
    mix(m.parts.size());
    mix(m.car ? 1 : 0);
    for (const Part& p : m.parts) {
        mix(p.vertices.size());
        mix(p.faces.size());
        mix(uint64_t(p.flags));
        if (!p.vertices.empty()) {
            const Vec3i16& v = p.vertices[p.vertices.size() / 2];
            mix(uint16_t(v.x) | uint64_t(uint16_t(v.y)) << 16 | uint64_t(uint16_t(v.z)) << 32);
        }
        if (!p.faces.empty()) mix(p.faces[p.faces.size() / 2].material);
    }
    return h;
}

void build_object_mesh(const Model& m, const MaterialLibrary* lib, const std::vector<uint8_t>* linings, const TrackMeshOptions& o, ObjectMesh& mesh, bool animated_only) {
    static uint64_t serials = 0;
    mesh.serial = ++serials;
    mesh.check = object_check(m);
    mesh.tris.clear();
    mesh.left = false;
    mesh.parts.assign(m.parts.size(), {});
    for (size_t pi = 0; pi < m.parts.size(); ++pi) {
        const Part& part = m.parts[pi];
        ObjectMesh::Range& range = mesh.parts[pi];
        range.first = uint32_t(mesh.tris.size() / (size_t(ObjectMesh::kTriTexels) * 4));
        const bool env_part = (part.flags & 0x2000) && part.vertex_normals.size() >= part.vertices.size();
        for (int pass = 0; pass < 2; ++pass) {
            for (const Face& f : part.faces) {
                const Material* mat = lib ? lib->find(f.material) : nullptr;
                if (animated_only && mesh_face(m, part, f, mat)) continue;
                if (!object_face(part, f, mat) || (animated_only && part.frames.empty())) {
                    if (f.count >= 3) mesh.left = true;
                    continue;
                }
                const bool glass = mat && (mat->type >> 1) == 5;
                const bool lining = m.car && !part.wheel && mat && linings && (*linings)[size_t(mat - lib->materials().data())] != 0;
                const float nl = std::sqrt(float(f.normal[0]) * f.normal[0] + float(f.normal[1]) * f.normal[1] + float(f.normal[2]) * f.normal[2]);
                // (a face with holes is no underside: see-through bars and grilles over the bodywork,
                // the Bullet's chrome bars under its thruster, are in front of it)
                const bool under = m.car && (part.wheel || lining || (float(f.normal[1]) > 0.5f * nl && !(mat && texture_has_holes(*mat))));  // (Renderer::draw_model_into)
                if (under != (pass == 0)) continue;
                const bool has_texture = lib && mat && mat->width > 0 && mat->height > 0;
                const detail::FillMode mode = mode_of(mat, has_texture);
                const size_t n = f.count;
                const bool env = env_part && glass;
                float u[6]{}, v[6]{};
                bool clamp = has_texture && o.clamp_edges;
                for (size_t i = 0; i < n; ++i) {
                    if (mat && !env && f.vtx[i] < part.uvs.size()) {
                        u[i] = uv_at(part, f.vtx[i], 0) * float(mat->width) / 256.0f;
                        v[i] = uv_at(part, f.vtx[i], 1) * float(mat->height) / 256.0f;
                    }
                    if (mat && !(u[i] >= 0 && u[i] <= float(mat->width) && v[i] >= 0 && v[i] <= float(mat->height))) clamp = false;
                }
                int bits = int(mode);
                if (clamp) bits |= TrackMesh::kClampUv;
                if (o.textures) bits |= TrackMesh::kTexels;
                if (f.folded && o.folded) bits |= TrackMesh::kFolded;
                // (ours) A car's faces: every one, each triangle by its own side. The original's
                // lists for the direction the part is seen from and its faces' stored normals
                // leave holes close up (a camera near the body, below its middle, or a face
                // seen nearly edge on whose normal is a few degrees off), and the depth test
                // sorts out the rest.
                const bool every = m.car && part.frames.empty();
                if (every) bits |= TrackMesh::kFolded;
                int bits2 = !m.car ? 0 : part.wheel ? 3 : glass ? 2 : 1;
                if (lining) bits2 |= ObjectMesh::kLining;
                if (glass) bits2 |= ObjectMesh::kByReflection;
                if (env) bits2 |= ObjectMesh::kEnv;
                if (!part.frames.empty()) bits2 |= ObjectMesh::kOtherSide;
                const float flat = float(mode == detail::FillMode::Flat && mat && (mat->type >> 1) == 4 ? f.color : mat ? mat->color : 15);
                for (size_t k = 1; k + 1 < n; ++k) {
                    const size_t c[3] = {0, k, k + 1};
                    const Vec3i16 &pa = part.vertices[f.vtx[0]], &pb = part.vertices[f.vtx[k]], &pc = part.vertices[f.vtx[k + 1]];
                    mesh.tris.insert(mesh.tris.end(),
                                     {float(pa.x), float(pa.y), float(pa.z), u[0], float(pb.x), float(pb.y), float(pb.z), v[0], float(pc.x), float(pc.y), float(pc.z), u[k],
                                      v[k], u[k + 1], v[k + 1], float(bits), float(f.normal[0]), float(f.normal[1]), float(f.normal[2]), float(bits2),
                                      mat && lib ? float(mat - lib->materials().data()) : -1.0f, o.face_lists && !every ? float(f.lists) : 65535.0f, float(mat ? mat->frames : 0), flat});
                    for (int i = 0; i < 3; ++i) {
                        const auto& s = f.smooth[c[i]];
                        mesh.tris.insert(mesh.tris.end(), {s[0], s[1], s[2], i == 0 ? float(pi) : 0.0f});
                    }
                    for (int i = 0; i < 3; ++i) {
                        std::array<float, 3> e{};
                        if (env) e = part.vertex_normals[f.vtx[c[i]]];
                        mesh.tris.insert(mesh.tris.end(), {e[0], e[1], e[2], 0.0f});
                    }
                    ++range.count;
                    if (under) ++range.under;
                }
            }
        }
    }
}

} // namespace scr
