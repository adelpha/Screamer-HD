#include "core/track.h"

#include "core/archive.h"
#include "core/mipmaps.h"
#include "core/model_replace.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <map>
#include <climits>
#include <cmath>
#include <cstring>

namespace scr {
namespace {

int32_t le32(const std::vector<uint8_t>& d, size_t o) {
    int32_t v = 0;
    if (o + 4 <= d.size()) std::memcpy(&v, d.data() + o, 4);
    return v;
}

} // namespace

std::optional<MaterialLibrary> MaterialLibrary::parse(std::vector<uint8_t> mlb) {
    if (mlb.size() < 16) return std::nullopt;
    MaterialLibrary lib;
    const int32_t first_desc = le32(mlb, 4);
    if (first_desc <= 0 || first_desc % 16 || size_t(first_desc) > mlb.size()) return std::nullopt;
    for (size_t i = 0; i < size_t(first_desc) / 16; ++i) {
        Material m;
        const int32_t handler = le32(mlb, i * 16);
        const int32_t desc = le32(mlb, i * 16 + 4);
        m.type = handler / 16;
        m.width = le32(mlb, i * 16 + 8);
        m.height = le32(mlb, i * 16 + 12);
        if (desc > 0 && size_t(desc) + 12 <= mlb.size()) {
            m.frames = le32(mlb, size_t(desc));
            m.color = uint8_t(le32(mlb, size_t(desc) + 4));
            m.pixels = uint32_t(le32(mlb, size_t(desc) + 8));
            for (int f = 0; f < m.frames && f < 64 && size_t(desc) + 12 + 4 * size_t(f) <= mlb.size(); ++f)
                m.frame_pixels.push_back(uint32_t(le32(mlb, size_t(desc) + 8 + 4 * size_t(f))));
        }
        lib.materials_.push_back(m);
    }
    lib.data_ = std::move(mlb);
    static std::atomic<uint64_t> libraries{0};
    lib.serial_ = ++libraries;
    return lib;
}

const Material* MaterialLibrary::find(uint16_t offset) const {
    const size_t i = offset / 16;
    return i < materials_.size() ? &materials_[i] : nullptr;
}

size_t MaterialLibrary::add(Material m, const std::vector<uint8_t>& texels) {
    m.pixels = uint32_t(data_.size());
    m.frames = 1;
    m.frame_pixels = {m.pixels};
    data_.resize(data_.size() + size_t(m.height) * 256 + 4, 0);  // (rows 256 apart; four bytes can be read past a texel)
    for (int y = 0; y < m.height; ++y)
        std::copy_n(texels.begin() + std::ptrdiff_t(y) * m.width, m.width, data_.begin() + std::ptrdiff_t(m.pixels) + std::ptrdiff_t(y) * 256);
    materials_.push_back(m);
    uint64_t h = serial_ ^ 0x9e3779b97f4a7c15ull;
    for (const uint8_t b : texels) h = (h ^ b) * 1099511628211ull;
    serial_ = (h ^ uint64_t(m.width) << 20 ^ uint64_t(m.height) << 40 ^ uint64_t(m.type)) * 1099511628211ull | 1u << 31;  // (never a number parse gives)
    return materials_.size() - 1;
}

uint8_t MaterialLibrary::texel(const Material& m, int u, int v, int frame) const {
    if (m.width <= 0 || m.height <= 0) return m.color;
    u %= m.width;
    if (u < 0) u += m.width;
    v %= m.height;
    if (v < 0) v += m.height;
    const uint32_t base = m.frame_pixels.empty() ? m.pixels : m.frame_pixels[size_t(frame) % m.frame_pixels.size()];
    const size_t o = size_t(base) + size_t(v) * 256 + size_t(u);
    return o < data_.size() ? data_[o] : m.color;
}

std::optional<std::vector<Model>> parse_unr(const std::vector<uint8_t>& unr) {
    if (unr.size() < 8) return std::nullopt;
    const uint32_t data_size = uint32_t(le32(unr, 0)), count = uint32_t(le32(unr, 4));
    const size_t base = 8 + size_t(count) * 4;
    if (count > 10000 || base + data_size > unr.size()) return std::nullopt;
    std::vector<Model> out;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t off = uint32_t(le32(unr, 8 + 4 * size_t(i)));
        const uint32_t end = i + 1 < count ? uint32_t(le32(unr, 8 + 4 * size_t(i + 1))) : data_size;
        if (off >= data_size || end > data_size || end <= off) return std::nullopt;
        auto m = parse_model(unr.data() + base + off, end - off);
        if (!m) return std::nullopt;
        out.push_back(std::move(*m));
    }
    return out;
}

std::optional<std::vector<Placement>> parse_mmp(const std::vector<uint8_t>& mmp, size_t object_count) {
    if (mmp.size() < 1024) return std::nullopt;
    std::vector<Placement> out;
    for (int r = 0; r < 256; ++r) {
        const int32_t ro = le32(mmp, size_t(r) * 4);
        if (ro == -1) continue;
        if (ro < 0 || size_t(ro) + 1024 > mmp.size()) return std::nullopt;
        for (int c = 0; c < 256; ++c) {
            const int32_t co = le32(mmp, size_t(ro) + size_t(c) * 4);
            if (co == -1) continue;
            if (co < 0 || size_t(co) + 40 > mmp.size()) return std::nullopt;
            for (int slot = 0; slot < 2; ++slot) {
                const int32_t so = le32(mmp, size_t(co) + size_t(slot) * 4);
                const int32_t n = le32(mmp, size_t(co) + 20 + size_t(slot) * 4);
                for (int32_t k = 0; k < n; ++k) {
                    const size_t e = size_t(so) + size_t(k) * 64;
                    if (e + 64 > mmp.size()) return std::nullopt;
                    Placement p;
                    p.object = le32(mmp, e);
                    p.flags = le32(mmp, e + 4);
                    p.x = le32(mmp, e + 8);
                    p.y = le32(mmp, e + 12);
                    p.z = le32(mmp, e + 16);
                    p.ax = le32(mmp, e + 20);
                    p.ay = le32(mmp, e + 24);
                    p.az = le32(mmp, e + 28);
                    p.animation = le32(mmp, e + 32);
                    p.reflection = le32(mmp, e + 60);
                    p.slot = slot;
                    p.cell_row = r;
                    p.cell_col = c;
                    if (p.object >= 0 && size_t(p.object) < object_count) out.push_back(p);
                }
            }
        }
    }
    return out;
}

std::array<uint8_t, 256> build_darken_table(const uint8_t* rgb6, float factor) {
    std::array<uint8_t, 256> out{};
    for (int i = 0; i < 256; ++i) {
        float t[3];
        for (int c = 0; c < 3; ++c) t[c] = std::min(255.0f, float(rgb6[3 * i + c]) * factor);
        float best = 2.21e7f;
        int best_j = 0;
        for (int j = 0; j < 256; ++j) {
            float d = 0;
            for (int c = 0; c < 3; ++c) {
                const float e = float(rgb6[3 * j + c]) - t[c];
                d += e * e;
            }
            if (d < best) { best = d; best_j = j; }
        }
        out[size_t(i)] = uint8_t(best_j);
    }
    return out;
}

std::vector<ObjectTexture> object_textures(const Archive& archive, const MaterialLibrary& lib) {
    std::vector<ObjectTexture> out(lib.materials().size());
    std::vector<std::string> names;
    for (const ArchiveEntry& e : archive.entries()) {
        std::string n = e.name;
        for (char& c : n) c = char(std::toupper(static_cast<unsigned char>(c)));
        if (n.size() > 4 && n.compare(n.size() - 4, 4, ".3DX") == 0) names.push_back(n);
    }
    std::sort(names.begin(), names.end(), [](const std::string& a, const std::string& b) {
        const bool ca = a.compare(0, 4, "AUTO") == 0, cb = b.compare(0, 4, "AUTO") == 0;
        return ca != cb ? ca : a < b;
    });
    for (const std::string& n : names) {
        const auto bytes = archive.read(n);
        if (!bytes) continue;
        const auto m = parse_model(bytes->data(), bytes->size());
        if (!m) continue;
        std::string stem = n.substr(0, n.size() - 4);
        if (stem.compare(0, 5, "AAUTO") == 0) stem.erase(0, 1);  // (the menu's cars, MENU.DAT: the same models)
        for (size_t pi = 0; pi < m->parts.size(); ++pi) {
            for (size_t fi = 0; fi < m->parts[pi].faces.size(); ++fi) {
                const Material* mat = lib.find(m->parts[pi].faces[fi].material);
                if (!mat) continue;
                ObjectTexture& o = out[size_t(mat - lib.materials().data())];
                if (o.key) continue;
                uint64_t h = 0xcbf29ce484222325ull;
                const auto mix = [&](uint64_t v) {
                    for (int i = 0; i < 8; ++i) h = (h ^ ((v >> (8 * i)) & 0xff)) * 0x100000001b3ull;
                };
                for (char c : stem) mix(uint64_t(uint8_t(c)));
                mix(0x6f626a);  // "obj"
                mix(pi);
                mix(fi);
                o.key = ((h ^ (h >> 48)) & 0xffffffffffffull) | 1;  // (never 0)
                o.object = stem;
                o.part = m->parts[pi].name;
                o.face = int(fi);
            }
        }
    }
    return out;
}

std::optional<Model> load_object(const std::string& dat_path, const std::string& file_name) {
    auto a = Archive::open(dat_path);
    if (!a) return std::nullopt;
    auto bytes = a->read(file_name);
    if (!bytes) return std::nullopt;
    auto m = parse_model(bytes->data(), bytes->size());
    // (a car: its own smoothing angle)
    std::string head = file_name.substr(0, 4);
    for (char& c : head) c = char(std::toupper(static_cast<unsigned char>(c)));
    if (m && head == "AUTO")
        smooth_normals(*m, car_smoothing(), true);
    return m;
}

void parse_mmp_track_lines(const std::vector<uint8_t>& mmp, std::vector<TrackPoint>& points,
                           std::vector<TrackSection>& sections) {
    auto f32 = [&](size_t o) {
        float v = 0;
        if (o + 4 <= mmp.size()) std::memcpy(&v, mmp.data() + o, 4);
        return v;
    };
    if (mmp.size() < 1024) return;
    for (int r = 0; r < 256; ++r) {
        const int32_t ro = le32(mmp, size_t(r) * 4);
        if (ro < 0 || size_t(ro) + 1024 > mmp.size()) continue;
        for (int c = 0; c < 256; ++c) {
            const int32_t co = le32(mmp, size_t(ro) + size_t(c) * 4);
            if (co < 0 || size_t(co) + 40 > mmp.size()) continue;
            const size_t p2 = size_t(le32(mmp, size_t(co) + 8)), p3 = size_t(le32(mmp, size_t(co) + 12));
            const int32_t n2 = le32(mmp, size_t(co) + 28), n3 = le32(mmp, size_t(co) + 32);
            for (int32_t k = 0; k < n2 && p2 + 12 * size_t(k + 1) <= mmp.size(); ++k) {
                const size_t e = p2 + 12 * size_t(k);
                points.push_back({f32(e), le32(mmp, e + 4), le32(mmp, e + 8)});
            }
            for (int32_t k = 0; k < n3 && p3 + 28 * size_t(k + 1) <= mmp.size(); ++k) {
                const size_t e = p3 + 28 * size_t(k);
                sections.push_back({f32(e), le32(mmp, e + 4), le32(mmp, e + 8), le32(mmp, e + 12),
                                    le32(mmp, e + 16), le32(mmp, e + 20), le32(mmp, e + 24)});
            }
        }
    }
}

namespace {

template <typename F>
void for_each_ground_face(const Track& track, float x, float z, F&& f_) {
    constexpr float kAngle = 6.28318530718f / 2048.0f;
    for (const Placement& p : track.placements) {
        if (p.slot != 0 || std::fabs(float(p.x) - x) > 12288 || std::fabs(float(p.z) - z) > 12288) continue;
        // Into object space: undo the yaw (objects turn by -ay, see render3d.cpp).
        const float a = float(p.ay) * kAngle, c = std::cos(a), s = std::sin(a);
        const float dx = x - float(p.x), dz = z - float(p.z);
        const float lx = c * dx + s * dz, lz = -s * dx + c * dz;
        for (const Part& part : track.objects[size_t(p.object)].parts) {
            for (const Face& f : part.faces) {
                if (f.normal[1] == 0) continue;  // walls
                bool inside = false;
                for (int i = 0, j = f.count - 1; i < f.count; j = i++) {
                    const Vec3i16& vi = part.vertices[f.vtx[size_t(i)]];
                    const Vec3i16& vj = part.vertices[f.vtx[size_t(j)]];
                    if ((vi.z > lz) != (vj.z > lz) &&
                        lx < float(vj.x - vi.x) * (lz - float(vi.z)) / float(vj.z - vi.z) + float(vi.x))
                        inside = !inside;
                }
                if (!inside) continue;
                // Plane through the first vertex with the face normal.
                const Vec3i16& v0 = part.vertices[f.vtx[0]];
                const float nx = float(f.normal[0]), ny = float(f.normal[1]), nz = float(f.normal[2]);
                const float y = float(v0.y) - (nx * (lx - float(v0.x)) + nz * (lz - float(v0.z))) / ny + float(p.y);
                f_(y, part);
            }
        }
    }
}

} // namespace

std::optional<float> ground_height(const Track& track, float x, float z, float below_y) {
    std::optional<float> best;
    for_each_ground_face(track, x, z, [&](float y, const Part&) {
        if (y <= below_y && (!best || y > *best)) best = y;
    });
    return best;
}

std::optional<GroundHit> ground_query(const Track& track, int x, int z, bool walls_only) {
    // collision_query_cells: the 3x3 MMP cells around the probe in the order of the table at
    // 0x101cec; collision_query_cell_objects: each slot-0 placement of a cell whose collision
    // mesh (the object's first part) has the probe inside its bounding circle; the probe is
    // turned into the placement's frame and tried at +0, +10, +20 along x and z;
    // collision_test_object_faces(_b): the faces of draw order 0, collision_test_quad /
    // collision_test_triangle with 32-bit integer edge tests. All integer math wraps like the
    // original's 32-bit registers.
    static constexpr int kCellOrder[9][2] = {{0, 0}, {1, 0}, {-1, 0}, {0, 1}, {0, -1}, {1, 1}, {-1, -1}, {1, -1}, {-1, 1}};
    auto mul = [](int a, int b) { return int(uint32_t(a) * uint32_t(b)); };
    auto add = [](int a, int b) { return int(uint32_t(a) + uint32_t(b)); };
    auto sub = [](int a, int b) { return int(uint32_t(a) - uint32_t(b)); };
    const int row0 = (z + 0x100000) >> 13, col0 = (x + 0x100000) >> 13;
    for (const auto& [dc, dr] : kCellOrder) {
        const auto it = track.cells.find((row0 + dr) * 256 + (col0 + dc));
        if (it == track.cells.end()) continue;
        for (const int pi : it->second) {
            const Placement& p = track.placements[size_t(pi)];
            const Model& obj = track.objects[size_t(p.object)];
            if (obj.parts.empty()) continue;
            const Part& part = obj.parts[0];
            const int dx = sub(x, p.x), dz = sub(z, p.z);
            const int ex = sub(dx, part.bound_x), ez = sub(dz, part.bound_z);
            if (add(mul(ex, ex), mul(ez, ez)) > mul(part.bound_r, part.bound_r)) continue;
            const float angle = float(double(p.ay) * 0.0009765625 * double(3.1415927410125732f));
            int rx, rz;
            rotate_xz(rx, rz, dx, dz, angle);
            int px = add(rx, p.x), pz = add(rz, p.z);
            for (int t = 0; t < 3; ++t, px = add(px, 10), pz = add(pz, 10)) {
                for (const int fi : part.collision_faces) {
                    const Face& f = part.faces[size_t(fi)];
                    const int n = f.count == 4 ? 4 : 3;  // anything but a quad: its first three corners
                    int vx[4], vz[4];
                    for (int i = 0; i < n; ++i) {
                        const Vec3i16& v = part.vertices[f.vtx[size_t(i)]];
                        vx[i] = add(v.x, p.x);
                        vz[i] = add(v.z, p.z);
                    }
                    int minx = vx[0], maxx = vx[0], minz = vz[0], maxz = vz[0];
                    for (int i = 1; i < n; ++i) {
                        minx = std::min(minx, vx[i]); maxx = std::max(maxx, vx[i]);
                        minz = std::min(minz, vz[i]); maxz = std::max(maxz, vz[i]);
                    }
                    if (maxx < px || px < minx || maxz < pz || pz < minz) continue;
                    bool inside = true;
                    for (int i = 0; i < n && inside; ++i) {
                        const int j = (i + 1) % n;
                        const int e = add(mul(sub(vx[i], vx[j]), sub(pz, vz[i])), mul(sub(vz[j], vz[i]), sub(px, vx[i])));
                        if (e < 0) inside = false;
                    }
                    if (!inside) continue;
                    GroundHit hit;
                    hit.surface = part.name.size() > 3 ? part.name[3] : char(0);
                    if (walls_only) return hit;
                    if (f.normal[1] == 0) continue;
                    // the normal turned back into the world (rotate_xz by -angle)
                    rotate_xz(hit.normal_x, hit.normal_z, f.normal[0], f.normal[2], -angle);
                    const Vec3i16& v0 = part.vertices[f.vtx[0]];
                    const int num = add(mul(sub(px, vx[0]), f.normal[0]), mul(sub(pz, vz[0]), f.normal[2]));
                    hit.y = add(int(int64_t(-int64_t(num)) / f.normal[1]), add(v0.y, p.y));
                    return hit;
                }
            }
        }
    }
    return std::nullopt;
}

const TrackPoint* nearest_track_point(const Track& track, int x, int z) {
    const TrackPoint* best = nullptr;
    int64_t bd = 0;
    for (const TrackPoint& p : track.points) {
        const int64_t dx = p.x - x, dz = p.z - z, d = dx * dx + dz * dz;
        if (!best || d < bd) { best = &p; bd = d; }
    }
    return best;
}

const TrackSection* nearest_track_section(const Track& track, int x, int z) {
    const TrackSection* best = nullptr;
    int64_t bd = 0;
    for (const TrackSection& s : track.sections) {
        const int64_t dx = s.x - x, dz = s.z - z, d = dx * dx + dz * dz;
        if (!best || d < bd) { best = &s; bd = d; }
    }
    return best;
}

void weld_road_joints(Track& t, double reach) {
    t.welds.assign(t.placements.size(), {});
    struct Corner {
        double x, y, z;
        int placement;
        std::vector<std::pair<uint16_t, uint16_t>> vertices;  // (part, vertex): every vertex at this spot
        bool line = false;  // a corner of a painted line (Face::strip)
    };
    std::vector<Corner> corners;
    std::vector<std::array<double, 9>> turned(t.placements.size());
    const double unit = 6.28318530717958647692 / 2048.0;
    for (size_t pi = 0; pi < t.placements.size(); ++pi) {
        const Placement& p = t.placements[pi];
        if (p.object < 0 || size_t(p.object) >= t.objects.size()) continue;
        if (p.slot != 0 && !t.objects[size_t(p.object)].has_strips) continue;  // (road, wherever it is listed)
        // the renderer's turn of a placed object: yaw about y (the other way round), pitch, roll
        const double ax = p.ax * unit, ay = -p.ay * unit, az = p.az * unit;
        const double cy = std::cos(ay), sy = std::sin(ay), cx = std::cos(ax), sx = std::sin(ax), cz = std::cos(az), sz = std::sin(az);
        std::array<double, 9>& r = turned[pi];
        r = {cy * cz + sy * sx * sz, -cy * sz + sy * sx * cz, sy * cx, cx * sz, cx * cz, -sx, -sy * cz + cy * sx * sz, sy * sz + cy * sx * cz, cy * cx};
        std::map<std::array<int, 3>, size_t> seen;  // spot in the object -> its corner
        const Model& m = t.objects[size_t(p.object)];
        for (size_t part_index = 0; part_index < m.parts.size(); ++part_index) {
            const Part& part = m.parts[part_index];
            if (part.angles != std::array<int32_t, 3>{} || !part.frames.empty()) continue;
            for (const Face& f : part.faces)
                for (int i = 0; i < f.count && i < 6; ++i) {
                    if (!((f.open_edges >> i) & 1)) continue;
                    for (const uint16_t vi : {f.vtx[size_t(i)], f.vtx[size_t((i + 1) % f.count)]}) {
                        if (vi >= part.vertices.size()) continue;
                        const Vec3i16& v = part.vertices[vi];
                        const std::array<int, 3> spot{v.x + part.offset[0], v.y + part.offset[1], v.z + part.offset[2]};
                        auto [it, fresh] = seen.try_emplace(spot, corners.size());
                        if (fresh)
                            corners.push_back({r[0] * spot[0] + r[1] * spot[1] + r[2] * spot[2] + p.x, r[3] * spot[0] + r[4] * spot[1] + r[5] * spot[2] + p.y,
                                               r[6] * spot[0] + r[7] * spot[1] + r[8] * spot[2] + p.z, int(pi), {}});
                        if (f.strip) corners[it->second].line = true;
                        auto& list = corners[it->second].vertices;
                        const std::pair<uint16_t, uint16_t> ref{uint16_t(part_index), vi};
                        if (std::find(list.begin(), list.end(), ref) == list.end()) list.push_back(ref);
                    }
                }
        }
    }
    // 1. How far each piece's end lies from its neighbour's: every corner's nearest corner of
    //    another piece, where each is the other's nearest, gives one distance (each way); the
    //    middle one of a pair of pieces is its offset. (Most pieces miss each other by some
    //    twenty units; the hill sections of MAP2 are placed some 107 units into each other.)
    const double far = reach * 2.5;
    std::map<std::pair<int, int>, std::vector<int>> grid;
    auto cell = [&](double v) { return int(std::floor(v / far)); };
    for (size_t i = 0; i < corners.size(); ++i) grid[{cell(corners[i].x), cell(corners[i].z)}].push_back(int(i));
    std::vector<int> nearest(corners.size(), -1);
    for (size_t i = 0; i < corners.size(); ++i) {
        const Corner& a = corners[i];
        double best = far * far;
        for (int gx = cell(a.x) - 1; gx <= cell(a.x) + 1; ++gx)
            for (int gz = cell(a.z) - 1; gz <= cell(a.z) + 1; ++gz) {
                const auto it = grid.find({gx, gz});
                if (it == grid.end()) continue;
                for (const int j : it->second) {
                    const Corner& b = corners[size_t(j)];
                    if (b.placement == a.placement) continue;
                    const double d = (a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z);
                    if (d < best) {
                        best = d;
                        nearest[i] = j;
                    }
                }
            }
    }
    std::map<std::pair<int, int>, std::vector<std::array<double, 3>>> offsets;
    for (size_t i = 0; i < corners.size(); ++i) {
        const int j = nearest[i];
        if (j < 0 || nearest[size_t(j)] != int(i) || corners[i].placement > corners[size_t(j)].placement) continue;
        const Corner& a = corners[i];
        const Corner& b = corners[size_t(j)];
        offsets[{a.placement, b.placement}].push_back({b.x - a.x, b.y - a.y, b.z - a.z});
    }
    // 2. The corners of two pieces that belong together: each corner of the one with the
    //    corner of the other nearest to where the offset puts it, one for one, the closest
    //    first. (By nearness alone the two corners at the end of a narrow line, the yellow
    //    ones at the road's edge, both go to the same corner and the end is drawn to a point.)
    std::vector<std::vector<int>> of_placement(t.placements.size());
    for (size_t i = 0; i < corners.size(); ++i) of_placement[size_t(corners[i].placement)].push_back(int(i));
    std::vector<int> group(corners.size());
    for (size_t i = 0; i < corners.size(); ++i) group[i] = int(i);
    auto find = [&](int i) {
        while (group[size_t(i)] != i) i = group[size_t(i)] = group[size_t(group[size_t(i)])];
        return i;
    };
    constexpr double kNear = 24.0;  // how close to the expected spot the other corner must be
    constexpr double kNearLine = 64.0;
    std::vector<char> taken(corners.size(), 0);
    for (auto& [pieces, list] : offsets) {
        std::array<double, 3> d{};
        for (size_t k = 0; k < 3; ++k) {
            std::vector<double> v;
            for (const auto& o : list) v.push_back(o[k]);
            std::nth_element(v.begin(), v.begin() + ptrdiff_t(v.size() / 2), v.end());
            d[k] = v[v.size() / 2];
        }
        struct Match {
            double dist;
            int a, b;
        };
        std::vector<Match> matches;
        for (const int i : of_placement[size_t(pieces.first)]) {
            const Corner& a = corners[size_t(i)];
            for (const int j : of_placement[size_t(pieces.second)]) {
                const Corner& b = corners[size_t(j)];
                const double ex = a.x + d[0] - b.x, ey = a.y + d[1] - b.y, ez = a.z + d[2] - b.z;
                const double dist = ex * ex + ey * ey + ez * ez;
                // (where a wide line meets a narrow one, their inner corners are further from
                // each other than the pieces are: lines' corners may be that much off)
                const double near = a.line && b.line ? kNearLine : kNear;
                if (dist < near * near) matches.push_back({dist, i, j});
            }
        }
        std::sort(matches.begin(), matches.end(), [](const Match& x, const Match& y) { return x.dist < y.dist; });
        for (const Match& m : matches) {
            if (taken[size_t(m.a)] || taken[size_t(m.b)]) continue;
            taken[size_t(m.a)] = taken[size_t(m.b)] = 1;
            group[size_t(find(m.a))] = find(m.b);
        }
        for (const Match& m : matches) taken[size_t(m.a)] = taken[size_t(m.b)] = 0;  // (one for one within these two pieces only)
    }
    // 3. All the corners that go together (also by way of a third piece: the road, its verge
    //    and the next piece of each) are drawn at their middle.
    std::map<int, std::vector<int>> groups;
    for (size_t i = 0; i < corners.size(); ++i) groups[find(int(i))].push_back(int(i));
    for (const auto& [root, members] : groups) {
        if (members.size() < 2) continue;
        // (two corners of one piece in a group: they are not the same spot, leave them all)
        bool twice = false;
        for (size_t i = 0; i < members.size() && !twice; ++i)
            for (size_t j = i + 1; j < members.size(); ++j)
                if (corners[size_t(members[i])].placement == corners[size_t(members[j])].placement) twice = true;
        if (twice) continue;
        double mx = 0, my = 0, mz = 0;
        for (const int i : members) {
            mx += corners[size_t(i)].x;
            my += corners[size_t(i)].y;
            mz += corners[size_t(i)].z;
        }
        mx /= double(members.size());
        my /= double(members.size());
        mz /= double(members.size());
        for (const int i : members) {
            const Corner& a = corners[size_t(i)];
            // to the middle of the group, turned back into the object's axes
            const double wx = mx - a.x, wy = my - a.y, wz = mz - a.z;
            if (wx == 0 && wy == 0 && wz == 0) continue;
            const std::array<double, 9>& r = turned[size_t(a.placement)];
            const float dx = float(r[0] * wx + r[3] * wy + r[6] * wz), dy = float(r[1] * wx + r[4] * wy + r[7] * wz), dz = float(r[2] * wx + r[5] * wy + r[8] * wz);
            for (const auto& [part, vertex] : a.vertices) t.welds[size_t(a.placement)].push_back({part, vertex, dx, dy, dz});
        }
    }
}

int settle_still_parts(Track& t) {
    std::vector<char> met(t.objects.size(), 0);
    for (const Placement& p : t.placements)
        if (p.slot == 0 && p.object >= 0 && size_t(p.object) < met.size()) met[size_t(p.object)] = 1;
    // the matrix of a part that is not turned: y and z swapped (Part::frames)
    static constexpr std::array<int16_t, 9> kStill{16383, 0, 0, 0, 0, 16383, 0, 16383, 0};
    int settled = 0;
    for (size_t oi = 0; oi < t.objects.size(); ++oi) {
        Model& m = t.objects[oi];
        if (met[oi] || m.car) continue;
        std::vector<size_t> still;
        for (size_t pi = 0; pi < m.parts.size(); ++pi) {
            const Part& p = m.parts[pi];
            if (p.frames.empty() || (p.flags & 0x2000)) continue;
            if (!std::equal(kStill.begin(), kStill.end(), p.frames[0].begin())) continue;
            if (std::any_of(p.frames.begin(), p.frames.end(), [&](const auto& f) { return f != p.frames[0]; })) continue;
            // (a face left out of some draw orders: those go by the part's own axes)
            if (std::any_of(p.faces.begin(), p.faces.end(), [](const Face& f) { return f.lists != 0xffff; })) continue;
            still.push_back(pi);
        }
        if (still.empty()) continue;
        m.key = object_key(m);
        const auto settle = [](Part& p, const std::array<int16_t, 12>& frame) {
            for (Vec3i16& v : p.vertices) std::swap(v.y, v.z);
            // (the animated parts' faces are seen from the other side of their normals)
            for (Face& f : p.faces) f.normal = {-f.normal[0], -f.normal[2], -f.normal[1]};
            std::swap(p.bound_y, p.bound_z);
            p.offset = {frame[9], frame[10], frame[11]};
            p.angles = {};
            p.frames.clear();
        };
        for (const size_t pi : still) {
            const auto frame = m.parts[pi].frames[0];
            settle(m.parts[pi], frame);
            for (auto& lod : m.lods)
                if (pi < lod.size() && lod[pi].present) settle(lod[pi].part, frame);
        }
        compute_bounds(m);
        // (no road, however narrow its faces)
        m.has_strips = false;
        for (const size_t pi : still)
            for (Face& f : m.parts[pi].faces) f.strip = false;
        settled += int(still.size());
    }
    if (settled) ++t.geometry_version;
    return settled;
}

std::optional<Track> load_track(const std::string& dat_path, const std::string& name) {
    auto a = Archive::open(dat_path);
    if (!a) return std::nullopt;
    auto unr = a->read(name + ".UNR");
    auto mmp = a->read(name + ".MMP");
    auto mlb = a->read(name + ".MLB");
    auto col = a->read(name + ".COL");
    if (!unr || !mmp || !mlb || !col || col->size() < 768) return std::nullopt;
    Track t;
    if (name.size() == 4 && name.compare(0, 3, "MAP") == 0 && name[3] >= '1' && name[3] <= '9') t.map = name[3] - '0';
    auto objects = parse_unr(*unr);
    if (!objects) return std::nullopt;
    t.objects = std::move(*objects);
    auto placements = parse_mmp(*mmp, t.objects.size());
    if (!placements) return std::nullopt;
    t.placements = std::move(*placements);
    for (size_t i = 0; i < t.placements.size(); ++i)
        if (t.placements[i].slot == 0) t.cells[t.placements[i].cell_row * 256 + t.placements[i].cell_col].push_back(int(i));
    parse_mmp_track_lines(*mmp, t.points, t.sections);
    t.materials = MaterialLibrary::parse(std::move(*mlb));
    if (!t.materials) return std::nullopt;
    t.palette = palette_from_vga(col->data());
    t.darken = build_darken_table(col->data(), 0.6f);
    t.darken075 = build_darken_table(col->data(), 0.75f);
    if (auto smg = a->read(name + ".SMG"); smg && smg->size() >= 64 * 256) t.shade_table = std::move(*smg);
    if (auto bck = a->read(name + ".BCK")) t.background = decode_pcx(*bck);
    t.object_textures = object_textures(*a, *t.materials);
    t.mips = std::make_shared<const MipSet>(build_mipmaps(*t.materials, t.palette));
    weld_road_joints(t);
    return t;
}

} // namespace scr
