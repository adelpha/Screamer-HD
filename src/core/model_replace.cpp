#include "core/model_replace.h"

#include "core/mipmaps.h"
#include "core/texture_pack.h"

#include <SDL3/SDL_log.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>

namespace scr {

namespace {

constexpr uint64_t kKeyMask = 0xffffffffffffull;

struct Fnv {
    uint64_t h = 1469598103934665603ull;
    void byte(uint8_t b) { h = (h ^ b) * 1099511628211ull; }
    void i16(int v) { byte(uint8_t(v)), byte(uint8_t(unsigned(v) >> 8)); }
    void i32(int64_t v) {
        for (int k = 0; k < 4; ++k) byte(uint8_t(uint64_t(v) >> (8 * k)));
    }
};

std::string lower(std::string s) {
    for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// A material's number from an objexport name ("213_7db0a217b6aa_58x100_t14"), else -1.
int material_number(const std::string& name) {
    size_t i = 0;
    while (i < name.size() && std::isdigit(static_cast<unsigned char>(name[i]))) ++i;
    if (i == 0 || i > 5 || (i < name.size() && name[i] != '_')) return -1;
    return std::atoi(name.substr(0, i).c_str());
}

// The picture in the track's palette: the nearest colour of each texel (texel 0, a hole, for the
// transparent ones), a whole fraction of its size no larger than 256 a side.
bool make_material(const Palette& pal, const RgbaImage& img, Material& m, std::vector<uint8_t>& texels) {
    if (img.width <= 0 || img.height <= 0) return false;
    int k = 1;
    while ((img.width + k - 1) / k > 256 || (img.height + k - 1) / k > 256) ++k;
    m = Material{};
    m.width = std::max(1, img.width / k);
    m.height = std::max(1, img.height / k);
    const RgbaImage small = resample(img, m.width, m.height);
    bool holes = false;
    texels.assign(size_t(m.width) * size_t(m.height), 0);
    std::map<uint32_t, uint8_t> near;
    double sum[3]{};
    int solid = 0;
    for (size_t i = 0; i < texels.size(); ++i) {
        const uint8_t* p = &small.pixels[i * 4];
        if (p[3] < 128) {
            holes = true;
            continue;
        }
        const uint32_t c = uint32_t(p[0]) << 16 | uint32_t(p[1]) << 8 | p[2];
        auto it = near.find(c);
        if (it == near.end()) {
            int best = 1, bd = 1 << 30;
            for (int q = 1; q < 256; ++q) {
                const int dr = int(pal[size_t(q)].r) - p[0], dg = int(pal[size_t(q)].g) - p[1], db = int(pal[size_t(q)].b) - p[2];
                const int d = 3 * dr * dr + 4 * dg * dg + 2 * db * db;
                if (d < bd) bd = d, best = q;
            }
            it = near.emplace(c, uint8_t(best)).first;
        }
        texels[i] = it->second;
        for (int q = 0; q < 3; ++q) sum[q] += p[q];
        ++solid;
    }
    m.type = holes ? 3 : 1;
    m.frames = 1;
    int best = 1, bd = 1 << 30;
    for (int q = 1; q < 256 && solid; ++q) {
        const double dr = pal[size_t(q)].r - sum[0] / solid, dg = pal[size_t(q)].g - sum[1] / solid, db = pal[size_t(q)].b - sum[2] / solid;
        const int d = int(dr * dr + dg * dg + db * db);
        if (d < bd) bd = d, best = q;
    }
    m.color = uint8_t(best);
    return true;
}

struct ObjFace {
    std::vector<std::array<int, 2>> corners;  // position, texture coordinate (0-based; -1: none)
    std::string material;
};
struct Obj {
    std::vector<std::array<double, 3>> v;
    std::vector<std::array<double, 2>> vt;
    std::vector<ObjFace> faces;
};

bool read_obj(const std::string& path, Obj& o, std::string& why) {
    std::ifstream in(path);
    if (!in) return why = "cannot read it", false;
    std::string line, mat;
    int n = 0;
    while (std::getline(in, line)) {
        ++n;
        std::istringstream s(line);
        std::string w;
        if (!(s >> w)) continue;
        if (w == "v") {
            std::array<double, 3> p{};
            if (!(s >> p[0] >> p[1] >> p[2])) return why = "line " + std::to_string(n) + ": a position without three numbers", false;
            o.v.push_back(p);
        } else if (w == "vt") {
            std::array<double, 2> t{};
            if (!(s >> t[0])) return why = "line " + std::to_string(n) + ": a texture coordinate without numbers", false;
            if (!(s >> t[1])) t[1] = 0;
            o.vt.push_back(t);
        } else if (w == "usemtl") {
            s >> mat;
        } else if (w == "f") {
            ObjFace f;
            f.material = mat;
            std::string c;
            while (s >> c) {
                const auto idx = [&](const std::string& t, size_t count) {
                    if (t.empty()) return -1;
                    const int i = std::atoi(t.c_str());
                    return i > 0 ? i - 1 : i < 0 ? int(count) + i : -2;
                };
                const size_t a = c.find('/');
                const int vi = idx(c.substr(0, a), o.v.size());
                int ti = -1;
                if (a != std::string::npos) {
                    const size_t b = c.find('/', a + 1);
                    ti = idx(c.substr(a + 1, b == std::string::npos ? std::string::npos : b - a - 1), o.vt.size());
                }
                if (vi < 0 || size_t(vi) >= o.v.size() || ti < -1 || (ti >= 0 && size_t(ti) >= o.vt.size()))
                    return why = "line " + std::to_string(n) + ": a corner that is not there", false;
                f.corners.push_back({vi, ti});
            }
            if (f.corners.size() >= 3) o.faces.push_back(std::move(f));
        }
    }
    if (o.faces.empty()) return why = "no faces", false;
    return true;
}

int16_t to_i16(double x) { return int16_t(std::clamp(std::lround(x), -32767l, 32767l)); }

} // namespace

uint64_t object_key(const Model& m) {
    if (m.key) return m.key;
    Fnv f;
    f.i32(int64_t(m.parts.size()));
    for (const Part& p : m.parts) {
        f.i32(int64_t(p.vertices.size()));
        for (const Vec3i16& v : p.vertices) f.i16(v.x), f.i16(v.y), f.i16(v.z);
        f.i32(int64_t(p.uvs.size()));
        for (const auto& uv : p.uvs) f.i16(uv[0]), f.i16(uv[1]);
        f.i32(int64_t(p.faces.size()));
        for (const Face& fc : p.faces) {
            f.byte(fc.count);
            for (int k = 0; k < fc.count && k < 6; ++k) f.i16(fc.vtx[size_t(k)]);
            f.i16(fc.material);
        }
    }
    return f.h & kKeyMask;
}

uint64_t model_texture_key(const std::string& name) {
    Fnv f;
    for (char c : "model picture " + lower(name)) f.byte(uint8_t(c));
    return f.h & kKeyMask;
}

std::string material_obj_name(const MaterialLibrary& lib, const Material& m, const Palette& palette) {
    return std::to_string(&m - lib.materials().data()) + "_" + hash_name(texture_hash(lib, m, palette)) + "_" + std::to_string(m.width) + "x" +
           std::to_string(m.height) + "_t" + std::to_string(m.type);
}

std::string object_to_obj(const Model& m, const MaterialLibrary& lib, const Palette& palette, const std::string& title) {
    std::ostringstream o;
    o << "# " << title << " (game units, y up; x mirrored from the game's axes; faces anticlockwise from the front)\n";
    int base = 1;
    for (const Part& p : m.parts) {
        o << "o " << (p.name.empty() ? "part" : p.name) << "\n";
        if (p.offset != std::array<int32_t, 3>{} || p.angles != std::array<int32_t, 3>{})
            o << "# (placed in the object at " << p.offset[0] << " " << p.offset[1] << " " << p.offset[2] << ", turned " << p.angles[0] << " " << p.angles[1] << " "
              << p.angles[2] << ": the replacement has one part, at the object's origin)\n";
        for (const Vec3i16& v : p.vertices) o << "v " << -v.x << " " << v.y << " " << v.z << "\n";
        for (size_t k = 0; k < p.vertices.size(); ++k) {
            const auto uv = k < p.uvs.size() ? p.uvs[k] : std::array<int16_t, 2>{0, 0};
            o << "vt " << uv[0] / 256.0 << " " << 1.0 - uv[1] / 256.0 << "\n";
        }
        std::string last;
        for (const Face& f : p.faces) {
            const Material* mat = lib.find(f.material);
            const std::string name = mat ? material_obj_name(lib, *mat, palette) : "none";
            if (name != last) o << "usemtl " << (last = name) << "\n";
            o << "f";
            // (mirrored: the other way round)
            for (int k = f.count; k-- > 0;) o << " " << base + f.vtx[size_t(k)] << "/" << base + f.vtx[size_t(k)];
            o << "\n";
        }
        base += int(p.vertices.size());
    }
    return o.str();
}

int replace_models(Track& t, const TexturePack& pack) {
    if (pack.models().empty() || !t.materials) return 0;
    std::map<uint64_t, std::vector<size_t>> by_key;
    for (size_t i = 0; i < t.objects.size(); ++i) by_key[object_key(t.objects[i])].push_back(i);
    std::vector<int> slot0(t.objects.size(), 0);
    for (const Placement& p : t.placements)
        if (p.slot == 0 && p.object >= 0 && size_t(p.object) < slot0.size()) slot0[size_t(p.object)] = 1;
    std::map<std::string, int> made;  // picture name -> its material
    int replaced = 0;
    bool new_materials = false;
    for (const auto& [key, path] : pack.models()) {
        const auto it = by_key.find(key);
        if (it == by_key.end()) continue;
        Obj obj;
        std::string why;
        if (!read_obj(path, obj, why)) {
            SDL_Log("models: %s: %s", path.c_str(), why.c_str());
            continue;
        }
        Part part;
        part.name = "model";
        std::map<std::array<int, 2>, uint16_t> corner_of;
        bool bad = false;
        for (const ObjFace& of : obj.faces) {
            int mi = material_number(of.material);
            if (mi < 0 || size_t(mi) >= t.materials->materials().size()) {
                const std::string name = lower(of.material);
                auto m = made.find(name);
                if (m == made.end()) {
                    Material mat;
                    std::vector<uint8_t> texels;
                    const auto img = pack.load(model_texture_key(name));
                    if (!img || !make_material(t.palette, *img, mat, texels)) {
                        SDL_Log("models: %s: no picture %s.png in the models folder", path.c_str(), of.material.c_str());
                        m = made.emplace(name, -1).first;
                    } else {
                        const int i = int(t.materials->add(mat, texels));
                        t.object_textures.resize(size_t(i) + 1);
                        t.object_textures[size_t(i)] = ObjectTexture{model_texture_key(name), "model", name, 0};
                        new_materials = true;
                        m = made.emplace(name, i).first;
                    }
                }
                mi = m->second;
            }
            if (mi < 0 || mi * 16 > 0xffff) continue;
            const Material* mat = t.materials->find(uint16_t(mi * 16));
            std::vector<uint16_t> idx;
            for (size_t c = of.corners.size(); c-- > 0;) {  // (mirrored: the other way round)
                const auto [vi, ti] = of.corners[c];
                auto [ci, fresh] = corner_of.try_emplace({vi, ti}, uint16_t(part.vertices.size()));
                if (fresh) {
                    const auto& p = obj.v[size_t(vi)];
                    if (std::fabs(p[0]) > 32000 || std::fabs(p[1]) > 32000 || std::fabs(p[2]) > 32000) bad = true;
                    part.vertices.push_back({to_i16(-p[0]), to_i16(p[1]), to_i16(p[2])});
                    const std::array<double, 2> uv = ti >= 0 ? obj.vt[size_t(ti)] : std::array<double, 2>{0, 0};
                    part.uvs.push_back({to_i16(uv[0] * 256.0), to_i16((1.0 - uv[1]) * 256.0)});
                }
                idx.push_back(ci->second);
            }
            // (more than six corners: a fan of triangles)
            for (size_t s = 0; s + 2 < idx.size();) {
                const size_t n = idx.size() <= 6 ? idx.size() : 3;
                std::vector<uint16_t> poly;
                if (idx.size() <= 6) poly = idx;
                else poly = {idx[0], idx[s + 1], idx[s + 2]};
                Face f;
                f.material = uint16_t(mi * 16);
                f.color = mat ? mat->color : 0;
                f.count = uint8_t(poly.size());
                for (size_t k = 0; k < poly.size(); ++k) f.vtx[k] = poly[k];
                // the normal by Newell's sums (the corners turn about the front; it points in)
                double nx = 0, ny = 0, nz = 0;
                for (size_t k = 0; k < poly.size(); ++k) {
                    const Vec3i16 &a = part.vertices[poly[k]], &b = part.vertices[poly[(k + 1) % poly.size()]];
                    nx += double(a.y - b.y) * (a.z + b.z);
                    ny += double(a.z - b.z) * (a.x + b.x);
                    nz += double(a.x - b.x) * (a.y + b.y);
                }
                const double len = std::sqrt(nx * nx + ny * ny + nz * nz);
                if (len > 0) {
                    const double out[3] = {nx / len, ny / len, nz / len};
                    for (int k = 0; k < 3; ++k) f.normal[size_t(k)] = int32_t(std::lround(-out[k] * 16384.0));
                    const Vec3i16& a = part.vertices[poly[0]];
                    f.plane = int32_t(std::lround(-(out[0] * a.x + out[1] * a.y + out[2] * a.z)));
                    part.faces.push_back(f);
                }
                if (n == idx.size()) break;
                ++s;
            }
        }
        if (bad || part.faces.empty() || part.vertices.size() > 0xffff) {
            SDL_Log("models: %s: %s", path.c_str(), bad ? "a corner further than 32000 from the middle" : "nothing to draw");
            continue;
        }
        for (auto& list : part.draw_order)
            for (size_t i = 0; i < part.faces.size(); ++i) list.push_back(uint16_t(i));
        for (const size_t oi : it->second) {
            Model& m = t.objects[oi];
            if (slot0[oi] || m.frames > 0 || m.car) {
                SDL_Log("models: %s: object %zu is %s, not replaced", path.c_str(), oi, m.frames > 0 ? "animated" : "one the cars meet");
                continue;
            }
            Model r;
            r.parts.push_back(part);
            r.draw_class = m.draw_class;
            compute_bounds(r);
            m = std::move(r);
            ++replaced;
            SDL_Log("models: %s in place of object %zu", path.c_str(), oi);
        }
    }
    if (new_materials) {
        // (the same materials as last time, in another copy of the track (the replay after a race):
        // their mipmaps again, not made again)
        static std::mutex lock;
        static uint64_t last_serial = 0;
        static Palette last_palette{};
        static std::shared_ptr<const MipSet> last_mips;
        const std::lock_guard<std::mutex> hold(lock);
        if (!last_mips || last_serial != t.materials->serial() || !(last_palette == t.palette)) {
            last_mips = std::make_shared<const MipSet>(build_mipmaps(*t.materials, t.palette));
            last_serial = t.materials->serial();
            last_palette = t.palette;
        }
        t.mips = last_mips;
    }
    if (replaced) ++t.geometry_version;
    return replaced;
}

} // namespace scr
