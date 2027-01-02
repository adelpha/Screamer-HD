#include "core/model3d.h"

#include <algorithm>
#include <map>
#include <cmath>
#include <cstring>
#include <set>

namespace scr {
namespace {

template <typename T>
bool rd(const uint8_t* d, size_t size, size_t off, T& out) {
    if (off + sizeof(T) > size) return false;
    std::memcpy(&out, d + off, sizeof(T));
    return true;
}

} // namespace

// (ours) A face stored without a normal (0, 0, 0): worked out from all its corners. One wall of
// MAP5's trade centre (acentro, face 18) has none, its first three corners being in one line,
// and was lit as if it faced the sky. Normals point against the corners' turning sense.
static void fill_empty_normals(Part& part) {
    for (Face& f : part.faces) {
        if (f.normal != std::array<int32_t, 3>{}) continue;
        double nx = 0, ny = 0, nz = 0;
        const Vec3i16& o = part.vertices[f.vtx[0]];
        for (int i = 1; i + 1 < f.count; ++i) {
            const Vec3i16& a = part.vertices[f.vtx[size_t(i)]];
            const Vec3i16& b = part.vertices[f.vtx[size_t(i + 1)]];
            const double ax = a.x - o.x, ay = a.y - o.y, az = a.z - o.z, bx = b.x - o.x, by = b.y - o.y, bz = b.z - o.z;
            nx -= ay * bz - az * by;
            ny -= az * bx - ax * bz;
            nz -= ax * by - ay * bx;
        }
        const double len = std::sqrt(nx * nx + ny * ny + nz * nz);
        if (len <= 0) continue;  // (no area: nothing of it to see)
        const double k = 16383.0 / len;
        f.normal = {int32_t(std::lround(nx * k)), int32_t(std::lround(ny * k)), int32_t(std::lround(nz * k))};
    }
}

std::optional<Model> parse_model(const uint8_t* d, size_t size) {
    int32_t nparts = 0;
    if (!rd(d, size, 0x14, nparts) || nparts < 0 || nparts > 64) return std::nullopt;
    Model m;
    // +0x10: frame count of an animated object (the MAP1 helmet, the MAP2 waterwheel), else -1
    int32_t frames = -1;
    rd(d, size, 0x10, frames);
    if (frames > 0 && frames < 4096) m.frames = frames;
    auto parse_part = [&](int32_t po) -> std::optional<Part> {
        if (po <= 0 || size_t(po) >= size) return std::nullopt;
        const size_t p = size_t(po);
        int32_t voff = 0, uvoff = 0, order0 = 0;
        if (!rd(d, size, p + 0x1c, voff) || !rd(d, size, p + 0x24, uvoff) || !rd(d, size, p + 0x28, order0)) return std::nullopt;
        Part part;
        for (size_t i = 0; i < 24 && p + 0x68 + i < size && d[p + 0x68 + i]; ++i) part.name.push_back(char(d[p + 0x68 + i]));
        rd(d, size, p + 0x18, part.flags);
        int32_t normals = 0, count = 0;
        if ((part.flags & 0x2000) && rd(d, size, p + 0x20, normals) && normals > 0 && rd(d, size, size_t(normals), count) &&
            count > 0 && count < 20000) {
            for (int32_t i = 0; i < count; ++i) {
                std::array<float, 3> n{};
                for (size_t c = 0; c < 3; ++c) {
                    const size_t o = size_t(normals) + 4 + size_t(i) * 12 + c * 4;
                    if (o + 4 <= size) std::memcpy(&n[c], d + o, 4);
                }
                part.vertex_normals.push_back(n);
            }
        }
        // Part placement (copied into the instance by engine_object_instance_init):
        // +0x0c -> { int32 ?, angle x, angle y, angle z, x, y, z }.
        int32_t xf = 0;
        if (rd(d, size, p + 0x0c, xf) && xf > 0) {
            for (size_t i = 0; i < 3; ++i) {
                rd(d, size, size_t(xf) + 4 + 4 * i, part.angles[i]);
                rd(d, size, size_t(xf) + 16 + 4 * i, part.offset[i]);
            }
            // Animated objects (object_load_bbox): from +0x1c, 0x30 bytes per frame, the part's
            // matrix (9 int16, 2.14) and position (3 int16), then their inverse.
            int32_t head = 0;
            rd(d, size, size_t(xf), head);
            const int32_t nframes = head == m.frames && size_t(xf) + 0x1c + size_t(m.frames) * 0x30 <= size ? m.frames : 0;
            for (int32_t f = 0; f < nframes; ++f) {
                std::array<int16_t, 12> fr{};
                for (size_t i = 0; i < 12; ++i) rd(d, size, size_t(xf) + 0x1c + size_t(f) * 0x30 + i * 2, fr[i]);
                part.frames.push_back(fr);
            }
        }

        if (voff <= 0) return std::nullopt;
        for (size_t v = size_t(voff);; v += 6) {
            Vec3i16 vx;
            if (!rd(d, size, v, vx.x)) return std::nullopt;
            if (uint16_t(vx.x) == 0x7fff) break;
            if (!rd(d, size, v + 2, vx.y) || !rd(d, size, v + 4, vx.z)) return std::nullopt;
            part.vertices.push_back(vx);
            std::array<int16_t, 2> uv{0, 0};
            if (uvoff > 0) {
                const size_t u = size_t(uvoff) + (v - size_t(voff));
                rd(d, size, u, uv[0]);
                rd(d, size, u + 2, uv[1]);
            }
            part.uvs.push_back(uv);
            if (part.vertices.size() > 20000) return std::nullopt;
        }

        // The 16 draw orders (one per view direction) usually all list every face, but a few
        // objects leave a face out of some of them: take the union, in list 0's order first.
        std::set<int> seen;
        std::vector<int> face_offsets;
        int32_t list0_count = 0;
        rd(d, size, p + 0x14, list0_count);
        rd(d, size, p, part.bound_r);
        rd(d, size, p + 4, part.bound_x);
        rd(d, size, p + 6, part.bound_y);
        rd(d, size, p + 8, part.bound_z);
        std::vector<int> list0;
        if (list0_count > 0 && list0_count < 20000)
            for (int32_t k = 0; k < list0_count; ++k) {
                uint16_t fo = 0;
                if (!rd(d, size, p + size_t(order0) + 2 * size_t(k), fo)) break;
                list0.push_back(fo);
            }
        std::vector<std::pair<int, int>> offset_to_face;
        for (size_t list = 0; list < 16; ++list) {
            int32_t order = 0;
            if (!rd(d, size, p + 0x28 + 4 * list, order)) break;
            for (size_t q = p + size_t(order);; q += 2) {
                int16_t fo = 0;
                if (!rd(d, size, q, fo) || fo <= 0) break;
                if (seen.insert(fo).second) face_offsets.push_back(fo);
            }
        }
        for (const int fo : face_offsets) {
            const size_t f = p + size_t(fo);
            Face face;
            uint16_t n = 0;
            uint16_t color = 0;
            if (!rd(d, size, f + 4, face.material) || !rd(d, size, f + 6, n) || !rd(d, size, f + 2, color)) return std::nullopt;
            face.color = uint8_t(color);
            if (n < 3 || n > 6) continue;
            face.count = uint8_t(n);
            bool ok = true;
            for (int i = 0; i < n; ++i) {
                uint16_t vo = 0;
                if (!rd(d, size, f + 8 + 2 * size_t(i), vo) || vo % 6 || vo / 6 >= part.vertices.size()) ok = false;
                face.vtx[size_t(i)] = uint16_t(vo / 6);
            }
            for (int i = 0; i < 3; ++i) rd(d, size, f + 0x14 + 4 * size_t(i), face.normal[size_t(i)]);
            rd(d, size, f + 0x20, face.plane);
            if (ok) {
                offset_to_face.push_back({fo, int(part.faces.size())});
                part.faces.push_back(face);
            }
        }
        if (part.frames.empty()) fill_empty_normals(part);
        for (size_t list = 0; list < 16; ++list) {
            int32_t order = 0;
            if (!rd(d, size, p + 0x28 + 4 * list, order)) break;
            for (size_t q = p + size_t(order);; q += 2) {
                int16_t fo = 0;
                if (!rd(d, size, q, fo) || fo <= 0) break;
                for (const auto& [o, i] : offset_to_face)
                    if (o == fo) {
                        part.draw_order[list].push_back(uint16_t(i));
                        break;
                    }
            }
        }
        for (Face& f : part.faces) f.lists = 0;
        for (size_t list = 0; list < 16; ++list)
            for (const uint16_t i : part.draw_order[list]) part.faces[i].lists |= uint16_t(1u << list);
        for (const int fo : list0)
            for (const auto& [o, i] : offset_to_face)
                if (o == fo) {
                    part.collision_faces.push_back(i);
                    break;
                }
        return part;
    };
    for (int32_t k = 0; k < nparts; ++k) {
        int32_t po = 0;
        if (!rd(d, size, 0x18 + 4 * size_t(k), po)) return std::nullopt;
        auto part = parse_part(po);
        if (!part) return std::nullopt;
        m.parts.push_back(std::move(*part));
    }
    rd(d, size, 0x32c, m.draw_class);
    // object_compute_depth: two simpler versions of each part for distant objects, the part
    // offset tables at +0x11c and +0x220 (65 entries further each); 0 = not drawn there.
    for (int lod = 1; lod <= 2; ++lod) {
        std::vector<LodPart> parts;
        bool any = false;
        for (int32_t k = 0; k < nparts; ++k) {
            int32_t po = 0, po0 = 0;
            rd(d, size, 0x18 + 0x104 * size_t(lod) + 4 * size_t(k), po);
            rd(d, size, 0x18 + 4 * size_t(k), po0);
            LodPart lp;
            if (po == po0) {
                lp.same = true;
            } else if (po > 0) {
                if (auto part = parse_part(po)) {
                    lp.part = std::move(*part);
                    lp.present = true;
                    any = true;
                }
            } else {
                any = true;  // left out at this distance
            }
            parts.push_back(std::move(lp));
        }
        if (any) m.lods[size_t(lod - 1)] = std::move(parts);
    }
    compute_bounds(m);
    return m;
}

CarParts find_car_parts(const Model& car) {
    CarParts out;
    for (size_t i = 0; i < car.parts.size(); ++i) {
        const std::string& n = car.parts[i].name;
        if (n == "fauto" || n == "rauto" || n == "MV_mauto" || n == "fai") out.body.push_back(int(i));
        if (car.parts[i].wheel) out.wheels.push_back(int(i));
        if (n == "flx" || n == "fli" || n == "frx" || n == "fri") out.steered.push_back(int(i));
    }
    return out;
}

// Faces narrower than this (model units) and at least half as long again are strips (the
// road's painted lines are about 127 wide and up to 1100 long, shorter in bends; its lanes
// are 665 and more wide).
constexpr double kStripWidth = 200.0;

namespace {
float g_car_smoothing = 60.0f;
}
void set_car_smoothing(float degrees) { g_car_smoothing = std::clamp(degrees, 0.0f, 180.0f); }
float car_smoothing() { return g_car_smoothing; }

// (ours) A few of the cars' faces have stored normals a few degrees off their corners' plane
// (Rising Sun: a face at each rear corner, 3 and 12 degrees), so the facing test hid them while
// still turned towards the eye: a hole at the rear corners seen from just behind. Their normal
// from the corners instead (Newell's, the same way round and length), where it is off by more
// than 2 degrees and less than 30 (more: a face whose corners don't make a plane at all).
void fit_car_normals(Model& model) {
    for (Part& part : model.parts) {
        if (part.wheel || !part.frames.empty()) continue;
        for (Face& f : part.faces) {
            const int n = std::min<int>(f.count, 6);
            if (n < 3) continue;
            double nx = 0, ny = 0, nz = 0;
            bool ok = true;
            for (int c = 0; c < n; ++c) {
                const size_t a = f.vtx[size_t(c)], b = f.vtx[size_t((c + 1) % n)];
                if (a >= part.vertices.size() || b >= part.vertices.size()) { ok = false; break; }
                const Vec3i16& p = part.vertices[a];
                const Vec3i16& q = part.vertices[b];
                nx += double(p.y - q.y) * double(p.z + q.z);
                ny += double(p.z - q.z) * double(p.x + q.x);
                nz += double(p.x - q.x) * double(p.y + q.y);
            }
            const double len = std::sqrt(nx * nx + ny * ny + nz * nz);
            const double sx = f.normal[0], sy = f.normal[1], sz = f.normal[2];
            const double slen = std::sqrt(sx * sx + sy * sy + sz * sz);
            if (!ok || len <= 0 || slen <= 0) continue;
            double c = (nx * sx + ny * sy + nz * sz) / len / slen;
            if (c < 0) { nx = -nx; ny = -ny; nz = -nz; c = -c; }
            if (c > std::cos(2.0 * 3.14159265 / 180.0) || c < std::cos(30.0 * 3.14159265 / 180.0)) continue;
            const double k = slen / len;
            f.normal = {int32_t(std::lround(nx * k)), int32_t(std::lround(ny * k)), int32_t(std::lround(nz * k))};
        }
    }
}

// (ours) the faces' corners' smooth normals (Face::smooth): those of the faces at that corner's
// position within degrees of the face's own averaged. across_parts: the parts placed without
// a turn and not moving (a car's body, in pieces: front, middle, rear), as one surface
void smooth_normals(Model& model, float degrees, bool across_parts) {
    const float crease = std::cos(std::clamp(degrees, 0.0f, 180.0f) * 3.14159265f / 180.0f);
    if (across_parts) fit_car_normals(model);
    struct Ref { size_t part, face; };
    std::vector<std::vector<size_t>> groups;  // parts smoothed together
    std::vector<size_t> joined;
    for (size_t pi = 0; pi < model.parts.size(); ++pi) {
        const Part& p = model.parts[pi];
        if (across_parts && !p.wheel && p.frames.empty() && p.angles == std::array<int32_t, 3>{})
            joined.push_back(pi);
        else
            groups.push_back({pi});
    }
    if (!joined.empty()) groups.push_back(joined);
    std::vector<std::vector<std::array<float, 3>>> out(model.parts.size());
    for (size_t pi = 0; pi < model.parts.size(); ++pi) {
        const Part& part = model.parts[pi];
        out[pi].resize(part.faces.size());
        for (size_t fi = 0; fi < part.faces.size(); ++fi) {
            const Face& f = part.faces[fi];
            const float x = -float(f.normal[0]), y = -float(f.normal[1]), z = -float(f.normal[2]);
            const float len = std::sqrt(x * x + y * y + z * z);
            out[pi][fi] = len > 0 ? std::array<float, 3>{x / len, y / len, z / len} : std::array<float, 3>{0, 1, 0};
        }
    }
    for (const auto& group : groups) {
        // corner position (in the object, for the parts joined) -> faces
        const auto key = [&](size_t pi, const Vec3i16& v) {
            const Part& p = model.parts[pi];
            const bool off = group.size() > 1;
            return std::array<int32_t, 3>{v.x + (off ? p.offset[0] : 0), v.y + (off ? p.offset[1] : 0), v.z + (off ? p.offset[2] : 0)};
        };
        std::map<std::array<int32_t, 3>, std::vector<Ref>> at;
        for (size_t pi : group) {
            const Part& part = model.parts[pi];
            for (size_t fi = 0; fi < part.faces.size(); ++fi)
                for (int c = 0; c < part.faces[fi].count && c < 6; ++c) {
                    const size_t vi = part.faces[fi].vtx[size_t(c)];
                    if (vi < part.vertices.size()) at[key(pi, part.vertices[vi])].push_back({pi, fi});
                }
        }
        if (group.size() > 1) {
            // (the pieces' edges don't always meet exactly: up to 8 units apart on some cars) the
            // faces at the positions within 8 units, each once
            std::map<std::array<int32_t, 3>, std::vector<Ref>> near;
            for (const auto& [k, refs] : at) {
                auto& all = near[k];
                for (const auto& [k2, refs2] : at) {
                    if (std::max({std::abs(k[0] - k2[0]), std::abs(k[1] - k2[1]), std::abs(k[2] - k2[2])}) > 8) continue;
                    for (const Ref& r : refs2)
                        if (std::none_of(all.begin(), all.end(), [&](const Ref& a) { return a.part == r.part && a.face == r.face; }))
                            all.push_back(r);
                }
            }
            // (and a corner partway along another piece's edge, where one long edge meets two
            // shorter ones: that edge's face too)
            for (auto& [k, all] : near)
                for (size_t pi : group) {
                    const Part& part = model.parts[pi];
                    for (size_t fi = 0; fi < part.faces.size(); ++fi) {
                        const Face& f = part.faces[fi];
                        if (std::any_of(all.begin(), all.end(), [&](const Ref& a) { return a.part == pi && a.face == fi; })) continue;
                        const int n = std::min<int>(f.count, 6);
                        for (int c = 0; c < n; ++c) {
                            const size_t va = f.vtx[size_t(c)], vb = f.vtx[size_t((c + 1) % n)];
                            if (va >= part.vertices.size() || vb >= part.vertices.size()) continue;
                            const auto a = key(pi, part.vertices[va]), b = key(pi, part.vertices[vb]);
                            const double ex = b[0] - a[0], ey = b[1] - a[1], ez = b[2] - a[2];
                            const double len2 = ex * ex + ey * ey + ez * ez;
                            if (len2 <= 0) continue;
                            const double t = ((k[0] - a[0]) * ex + (k[1] - a[1]) * ey + (k[2] - a[2]) * ez) / len2;
                            if (t <= 0.02 || t >= 0.98) continue;
                            const double dx = a[0] + ex * t - k[0], dy = a[1] + ey * t - k[1], dz = a[2] + ez * t - k[2];
                            if (dx * dx + dy * dy + dz * dz > 64.0) continue;
                            all.push_back({pi, fi});
                            break;
                        }
                    }
                }
            at = std::move(near);
        }
        for (size_t pi : group) {
            Part& part = model.parts[pi];
            for (size_t fi = 0; fi < part.faces.size(); ++fi) {
                Face& f = part.faces[fi];
                const auto& own = out[pi][fi];
                for (int c = 0; c < f.count && c < 6; ++c) {
                    std::array<float, 3> s = own;
                    const size_t vi = f.vtx[size_t(c)];
                    if (vi < part.vertices.size()) {
                        s = {0, 0, 0};
                        for (const Ref& r : at[key(pi, part.vertices[vi])]) {
                            const auto& n = out[r.part][r.face];
                            if (n[0] * own[0] + n[1] * own[1] + n[2] * own[2] < crease - 1e-6f) continue;
                            for (int k = 0; k < 3; ++k) s[size_t(k)] += n[size_t(k)];
                        }
                        const float len = std::sqrt(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]);
                        s = len > 0 ? std::array<float, 3>{s[0] / len, s[1] / len, s[2] / len} : own;
                    }
                    f.smooth[size_t(c)] = s;
                }
            }
        }
    }
}

void compute_bounds(Model& model) {
    smooth_normals(model, 45.0f, false);
    model.radius = 0;
    model.has_strips = false;
    model.flat = false;
    bool any = false, flat = true;
    int flat_y = 0;
    for (const Part& part : model.parts)
        for (const Vec3i16& v : part.vertices) {
            const int y = v.y + part.offset[1];
            if (!any) flat_y = y;
            else if (y != flat_y || part.angles != std::array<int32_t, 3>{}) flat = false;
            any = true;
        }
    model.flat = any && flat;
    model.flat_y = flat_y;
    std::vector<Part*> all;
    for (Part& part : model.parts) all.push_back(&part);
    for (auto& lod : model.lods)
        for (LodPart& lp : lod)
            if (lp.present) all.push_back(&lp.part);
    for (Part* pp : all) {
        Part& part = *pp;
        // the edges that only one face has (by where their ends are: vertices can be doubled)
        {
            auto key = [&](uint16_t a, uint16_t b) {
                auto at = [&](uint16_t i) {
                    const Vec3i16 v = i < part.vertices.size() ? part.vertices[i] : Vec3i16{};
                    return uint64_t(uint16_t(v.x)) | uint64_t(uint16_t(v.y)) << 16 | uint64_t(uint16_t(v.z)) << 32;
                };
                const uint64_t p = at(a), q = at(b);
                return std::pair<uint64_t, uint64_t>(std::min(p, q), std::max(p, q));
            };
            std::map<std::pair<uint64_t, uint64_t>, int> uses;
            for (const Face& f : part.faces)
                for (int i = 0; i < f.count && i < 6; ++i) ++uses[key(f.vtx[size_t(i)], f.vtx[size_t((i + 1) % f.count)])];
            for (Face& f : part.faces) {
                // narrow: its area over its longest edge
                {
                    double ax = 0, ay = 0, az = 0, longest = 0;
                    const int n = std::min<int>(f.count, 6);
                    auto vert = [&](int i) { const uint16_t k = f.vtx[size_t(i % n)]; return k < part.vertices.size() ? part.vertices[k] : Vec3i16{}; };
                    for (int i = 0; i < n; ++i) {
                        const Vec3i16 p = vert(i), q = vert(i + 1), o = vert(0);
                        const double px = p.x - o.x, py = p.y - o.y, pz = p.z - o.z, qx = q.x - o.x, qy = q.y - o.y, qz = q.z - o.z;
                        ax += py * qz - pz * qy;
                        ay += pz * qx - px * qz;
                        az += px * qy - py * qx;
                        longest = std::max(longest, std::sqrt(double(q.x - p.x) * (q.x - p.x) + double(q.y - p.y) * (q.y - p.y) + double(q.z - p.z) * (q.z - p.z)));
                    }
                    const double width = longest > 0 ? 0.5 * std::sqrt(ax * ax + ay * ay + az * az) / longest : 0;
                    f.strip = n >= 3 && width < kStripWidth && longest > 1.5 * width;
                    if (f.strip && pp < model.parts.data() + model.parts.size() && pp >= model.parts.data()) model.has_strips = true;
                }
                f.open_edges = 0;
                for (int i = 0; i < f.count && i < 6; ++i)
                    if (uses[key(f.vtx[size_t(i)], f.vtx[size_t((i + 1) % f.count)])] < 2) f.open_edges |= uint8_t(1 << i);
            }
        }        static const char* const kWheels[] = {"flx", "fli", "blx", "rli", "frx", "fri", "brx", "rri"};
        for (Face& f : part.faces) {
            if (f.count < 4 || f.vtx[0] >= part.vertices.size() || f.vtx[1] >= part.vertices.size() || f.vtx[2] >= part.vertices.size()) continue;
            const Vec3i16& a = part.vertices[f.vtx[0]];
            const Vec3i16& b = part.vertices[f.vtx[1]];
            const Vec3i16& c = part.vertices[f.vtx[2]];
            const double ux = b.x - a.x, uy = b.y - a.y, uz = b.z - a.z, vx = c.x - a.x, vy = c.y - a.y, vz = c.z - a.z;
            const double nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
            const double len = std::sqrt(nx * nx + ny * ny + nz * nz);
            if (len <= 0) continue;
            for (int i = 3; i < f.count; ++i) {
                if (f.vtx[size_t(i)] >= part.vertices.size()) continue;
                const Vec3i16& d = part.vertices[f.vtx[size_t(i)]];
                if (std::fabs(((d.x - a.x) * nx + (d.y - a.y) * ny + (d.z - a.z) * nz) / len) > 32.0) f.folded = true;
            }
        }
        part.wheel = std::find(std::begin(kWheels), std::end(kWheels), part.name) != std::end(kWheels);
        // cards: two faces with the same corners (by position), normals opposite
        {
            std::map<std::vector<std::array<int, 3>>, std::vector<size_t>> by_corners;
            for (size_t fi = 0; fi < part.faces.size(); ++fi) {
                const Face& f = part.faces[fi];
                std::vector<std::array<int, 3>> c;
                for (int i = 0; i < f.count && i < 6; ++i) {
                    if (f.vtx[size_t(i)] >= part.vertices.size()) break;
                    const Vec3i16& v = part.vertices[f.vtx[size_t(i)]];
                    c.push_back({v.x, v.y, v.z});
                }
                if (c.size() < 3 || c.size() != size_t(f.count)) continue;
                std::sort(c.begin(), c.end());
                by_corners[c].push_back(fi);
            }
            for (const auto& [corners, faces] : by_corners)
                for (size_t a : faces)
                    for (size_t b : faces) {
                        const Face& fa = part.faces[a];
                        const Face& fb = part.faces[b];
                        if (int64_t(fa.normal[0]) * fb.normal[0] + int64_t(fa.normal[1]) * fb.normal[1] + int64_t(fa.normal[2]) * fb.normal[2] < 0)
                            part.faces[a].card = true;
                    }
            // ... standing free of the rest of the part: every edge shared with cards only (a
            // wing, its fins and supports; not the vents and panels set into the bodywork)
            using Pos = std::array<int, 3>;
            std::map<std::pair<Pos, Pos>, std::vector<size_t>> edge_faces;
            auto pos = [&](uint16_t k) { const Vec3i16& v = part.vertices[k]; return Pos{v.x, v.y, v.z}; };
            for (size_t fi = 0; fi < part.faces.size(); ++fi) {
                const Face& f = part.faces[fi];
                for (int i = 0; i < f.count && i < 6; ++i) {
                    const uint16_t a = f.vtx[size_t(i)], b = f.vtx[size_t((i + 1) % f.count)];
                    if (a >= part.vertices.size() || b >= part.vertices.size()) continue;
                    Pos pa = pos(a), pb = pos(b);
                    if (pb < pa) std::swap(pa, pb);
                    edge_faces[{pa, pb}].push_back(fi);
                }
            }
            for (bool changed = true; changed;) {
                changed = false;
                for (const auto& [edge, faces] : edge_faces) {
                    bool all_cards = true;
                    for (size_t fi : faces) all_cards = all_cards && part.faces[fi].card;
                    if (all_cards) continue;
                    for (size_t fi : faces)
                        if (part.faces[fi].card) {
                            part.faces[fi].card = false;
                            changed = true;
                        }
                }
            }
        }
        if (part.wheel) model.car = true;
        if (part.vertices.empty()) {
            part.center = {};
            part.radius = 0;
            continue;
        }
        float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
        for (const Vec3i16& v : part.vertices) {
            const float c[3] = {float(v.x), float(v.y), float(v.z)};
            for (int i = 0; i < 3; ++i) {
                lo[i] = std::min(lo[i], c[i]);
                hi[i] = std::max(hi[i], c[i]);
            }
        }
        for (int i = 0; i < 3; ++i) part.center[size_t(i)] = (lo[i] + hi[i]) * 0.5f;
        float r2 = 0;
        for (const Vec3i16& v : part.vertices) {
            const float dx = float(v.x) - part.center[0], dy = float(v.y) - part.center[1], dz = float(v.z) - part.center[2];
            r2 = std::max(r2, dx * dx + dy * dy + dz * dz);
        }
        part.radius = std::sqrt(r2) + 1.0f;
        // However the part is turned, it stays within |offset| + |centre| + radius of the origin.
        const auto len = [](float x, float y, float z) { return std::sqrt(x * x + y * y + z * z); };
        model.radius = std::max(model.radius, len(float(part.offset[0]), float(part.offset[1]), float(part.offset[2])) +
                                                  len(part.center[0], part.center[1], part.center[2]) + part.radius);
    }
}

} // namespace scr

namespace scr {

Model mirror_model(const Model& model) {
    // which draw order the eye at (-x, y, z) uses for each the eye at (x, y, z) uses
    std::array<int, 16> other{};
    for (int i = 0; i < 16; ++i) other[size_t(i)] = i;
    for (int deg = 0; deg < 360; ++deg)
        for (const float y : {1.0f, -1.0f}) {
            const double a = (double(deg) + 0.5) * 3.14159265358979 / 180.0;
            const float x = float(std::cos(a)) * 1000.0f, z = float(std::sin(a)) * 1000.0f;
            other[size_t(draw_order_index(x, y, z))] = draw_order_index(-x, y, z);
        }
    const auto flip = [](int v) { return int16_t(std::clamp(-v, -32767, 32767)); };
    const auto mirror_part = [&](Part& p) {
        for (Vec3i16& v : p.vertices) v.x = flip(v.x);
        p.offset[0] = -p.offset[0];
        p.angles[1] = -p.angles[1];  // (a turn about y or z goes the other way in the mirror)
        p.angles[2] = -p.angles[2];
        for (auto& n : p.vertex_normals) n[0] = -n[0];
        p.center[0] = -p.center[0];
        p.bound_x = flip(p.bound_x);
        for (Face& f : p.faces) {
            const int n = std::min<int>(f.count, 6);
            std::reverse(f.vtx.begin(), f.vtx.begin() + n);
            std::reverse(f.smooth.begin(), f.smooth.begin() + n);
            f.normal[0] = -f.normal[0];
            for (auto& c : f.smooth) c[0] = -c[0];
            // open edges: edge i (corner i to i + 1) is now edge n - 2 - i
            uint8_t open = 0;
            for (int i = 0; i < n; ++i)
                if (f.open_edges >> i & 1) open |= uint8_t(1u << ((2 * n - 2 - i) % n));
            f.open_edges = open;
            uint16_t lists = 0;
            for (int i = 0; i < 16; ++i)
                if (f.lists >> i & 1) lists |= uint16_t(1u << other[size_t(i)]);
            f.lists = lists;
        }
        std::array<std::vector<uint16_t>, 16> orders;
        for (int i = 0; i < 16; ++i) orders[size_t(other[size_t(i)])] = p.draw_order[size_t(i)];
        p.draw_order = std::move(orders);
    };
    Model m = model;
    for (Part& p : m.parts) mirror_part(p);
    for (auto& lod : m.lods)
        for (LodPart& lp : lod)
            if (lp.present) mirror_part(lp.part);
    return m;
}

} // namespace scr
