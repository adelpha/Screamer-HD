#include "core/track_mesh.h"

#include "core/render3d.h"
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

void build_track_mesh(const Track& t, const TrackMeshOptions& o, TrackMesh& mesh) {
    static uint64_t serials = 0;
    mesh.serial = ++serials;
    mesh.tris.clear();
    mesh.parts.clear();
    mesh.ranges.assign(t.placements.size(), {});
    mesh.left.assign(t.placements.size(), 0);
    static constexpr float kClassBias[5] = {0.0f, 6000.0f, 3200.0f, 24000.0f, 800.0f};  // (Renderer::draw_placement_range)
    const MaterialLibrary* lib = t.materials ? &*t.materials : nullptr;
    for (size_t pl = 0; pl < t.placements.size(); ++pl) {
        const Placement& p = t.placements[pl];
        if (p.object < 0 || size_t(p.object) >= t.objects.size()) continue;
        const int instead = o.pure_depth && pl < t.depth_object.size() ? t.depth_object[pl] : -1;
        const Model& m = instead >= 0 ? t.depth_objects[size_t(instead)] : t.objects[size_t(p.object)];
        mesh.ranges[pl].first = uint32_t(mesh.tri_count());
        const bool seal_edges = p.slot == 0 || (m.has_strips && !o.seal_all);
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
                if (mesh_face(m, part, f, lib ? lib->find(f.material) : nullptr)) any = true;
                else mesh.left[pl] = 1;
            }
            if (!any) continue;
            const bool placed = part.angles != std::array<int32_t, 3>{};
            const Mat3 r = placed ? product(rot, placement_rotation(float(part.angles[0]), float(part.angles[1]), float(part.angles[2]))) : rot;
            const auto off = turn(rot, float(part.offset[0]), float(part.offset[1]), float(part.offset[2]));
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
                if (!mesh_face(m, part, f, mat)) continue;
                const bool has_texture = lib && mat && mat->width > 0 && mat->height > 0;
                const detail::FillMode mode = mode_of(mat, has_texture);
                const size_t n = f.count;
                float u[6]{}, v[6]{};
                bool clamp = has_texture && o.clamp_edges;
                for (size_t i = 0; i < n; ++i) {
                    if (mat && f.vtx[i] < part.uvs.size()) {
                        u[i] = float(part.uvs[f.vtx[i]][0]) * float(mat->width) / 256.0f;
                        v[i] = float(part.uvs[f.vtx[i]][1]) * float(mat->height) / 256.0f;
                    }
                    if (mat && !(u[i] >= 0 && u[i] <= float(mat->width) && v[i] >= 0 && v[i] <= float(mat->height))) clamp = false;
                }
                const auto nw = turn(r, float(f.normal[0]) / 16384.0f, float(f.normal[1]) / 16384.0f, float(f.normal[2]) / 16384.0f);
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
                    if (seal_edges) bits |= TrackMesh::kSealEdges;
                    if (strip) bits |= TrackMesh::kStrip;
                    if (f.folded && o.folded) bits |= TrackMesh::kFolded;
                    if (o.pure_depth) bits |= TrackMesh::kPureDepth;
                    // (a fourth corner: the one this triangle leaves out)
                    const auto& d = n == 4 ? pos[f.vtx[k == 1 ? 3 : 1]] : a;
                    mesh.tris.insert(mesh.tris.end(),
                                     {a[0], a[1], a[2], u[0], b[0], b[1], b[2], v[0], c[0], c[1], c[2], u[k], v[k], u[k + 1], v[k + 1], float(bits), nw[0], nw[1], nw[2],
                                      part_number, mat && lib ? float(mat - lib->materials().data()) : -1.0f, o.face_lists ? float(f.lists) : 65535.0f, float(p.animation),
                                      float(mat ? mat->frames : 0), bias, flat_y, flat, frame, d[0], d[1], d[2], n == 4 ? (k == 1 ? 1.0f : 2.0f) : 0.0f});
                }
            }
        }
        mesh.ranges[pl].count = uint32_t(mesh.tri_count()) - mesh.ranges[pl].first;
    }
    mesh.left_list.clear();
    for (size_t pl = 0; pl < mesh.left.size(); ++pl)
        if (mesh.left[pl]) mesh.left_list.push_back(uint32_t(pl));
}

} // namespace scr
