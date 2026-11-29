#include "core/depth_patch.h"

#include <algorithm>
#include <cmath>
#include <sstream>

namespace scr {

namespace {
#include "depth_patches.inc"  // (made by CMake: kPatches, name and bytes of every src/core/depth/*.txt)
}

std::string builtin_depth_patch(const std::string& track) {
    for (const auto& p : kPatches)
        if (track == p.name) return std::string(reinterpret_cast<const char*>(p.bytes), p.size);
    return {};
}

bool FacePatch::empty() const {
    return std::all_of(drop.begin(), drop.end(), [](float d) { return d == 0; }) && std::all_of(cut.begin(), cut.end(), [](uint8_t c) { return !c; });
}

bool DepthPatch::parse(const std::string& text, std::string* error) {
    const auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    faces.clear();
    std::istringstream in(text);
    std::string word;
    if (!(in >> word >> track >> placements) || word != "track") return fail("no track line");
    while (in >> word) {
        int p = 0, q = 0, f = 0, c = 0, r = 0;
        if (word != "face" || !(in >> p >> q >> f >> c >> r)) return fail("a face line expected at " + word);
        if (p < 0 || q < 0 || f < 0 || c < 1 || r < 1 || c > 256 || r > 256) return fail("a bad face line");
        FacePatch fp(c, r);
        for (float& d : fp.drop)
            if (!(in >> d)) return fail("numbers missing");
        for (int y = 0; y < r; ++y) {
            std::string row;
            if (!(in >> row) || int(row.size()) != c) return fail("a bad row of cuts");
            for (int x = 0; x < c; ++x) fp.cut[size_t(y * c + x)] = row[size_t(x)] == 'x';
        }
        faces[{p, q, f}] = std::move(fp);
    }
    return true;
}

std::string DepthPatch::serialize() const {
    std::ostringstream o;
    o << "track " << track << ' ' << placements << '\n';
    for (const auto& [key, f] : faces) {
        if (f.empty()) continue;
        o << "face " << std::get<0>(key) << ' ' << std::get<1>(key) << ' ' << std::get<2>(key) << ' ' << f.columns << ' ' << f.rows << '\n';
        for (int y = 0; y <= f.rows; ++y) {
            for (int x = 0; x <= f.columns; ++x) o << (x ? " " : "") << std::lround(f.drop[size_t(y * (f.columns + 1) + x)]);
            o << '\n';
        }
        for (int y = 0; y < f.rows; ++y) {
            for (int x = 0; x < f.columns; ++x) o << (f.cut[size_t(y * f.columns + x)] ? 'x' : '.');
            o << '\n';
        }
    }
    return o.str();
}

namespace {

// One face cut up along the grid into the part (its own vertices).
void add_patched(Part& part, const Part& from, const Face& face, const FacePatch& fp) {
    const auto corner = [&](int k) { return from.vertices[face.vtx[size_t(k)]]; };
    const auto uv = [&](int k) { return from.uvs[face.vtx[size_t(k)]]; };
    const auto mix = [](double a, double b, double c, double d, double s, double t) {
        return (a * (1 - s) + b * s) * (1 - t) + (d * (1 - s) + c * s) * t;
    };
    const int nc = fp.columns, nr = fp.rows;
    const size_t base = part.vertices.size();
    const auto node = [&](int x, int y) { return size_t(y * (nc + 1) + x); };
    const auto short_of = [](double v) { return int16_t(std::clamp(std::lround(v), -32768l, 32766l)); };
    for (int y = 0; y <= nr; ++y)
        for (int x = 0; x <= nc; ++x) {
            const double s = double(x) / nc, t = double(y) / nr;
            const Vec3i16 a = corner(0), b = corner(1), c = corner(2), d = corner(3);
            part.vertices.push_back({short_of(mix(a.x, b.x, c.x, d.x, s, t)), short_of(mix(a.y, b.y, c.y, d.y, s, t) - fp.drop[node(x, y)]),
                                     short_of(mix(a.z, b.z, c.z, d.z, s, t))});
            const auto ua = uv(0), ub = uv(1), uc = uv(2), ud = uv(3);
            part.uvs.push_back({short_of(mix(ua[0], ub[0], uc[0], ud[0], s, t)), short_of(mix(ua[1], ub[1], uc[1], ud[1], s, t))});
        }
    const auto emit = [&](std::initializer_list<size_t> nodes) {
        Face f = face;
        f.count = uint8_t(nodes.size());
        f.vtx = {};
        size_t k = 0;
        for (const size_t n : nodes) f.vtx[k++] = uint16_t(base + n);
        f.open_edges = 0x3f;
        f.lists = 0xffff;
        f.folded = f.strip = f.card = false;
        // the normal, on the side of the original's
        const auto &a = part.vertices[f.vtx[0]], &b = part.vertices[f.vtx[1]], &c = part.vertices[f.vtx[2]];
        const double ux = b.x - a.x, uy = b.y - a.y, uz = b.z - a.z, wx = c.x - a.x, wy = c.y - a.y, wz = c.z - a.z;
        double nx = uy * wz - uz * wy, ny = uz * wx - ux * wz, nz = ux * wy - uy * wx;
        const double len = std::sqrt(nx * nx + ny * ny + nz * nz);
        if (len <= 0) return;
        const double side = nx * face.normal[0] + ny * face.normal[1] + nz * face.normal[2] < 0 ? -16384.0 : 16384.0;
        f.normal = {int32_t(std::lround(nx / len * side)), int32_t(std::lround(ny / len * side)), int32_t(std::lround(nz / len * side))};
        part.faces.push_back(f);
    };
    // the cells that lie as they did, in rectangles; the rest as triangles
    std::vector<uint8_t> done(size_t(nc * nr));
    const auto level = [&](int x, int y) {
        return !fp.cut[size_t(y * nc + x)] && fp.drop[node(x, y)] == 0 && fp.drop[node(x + 1, y)] == 0 && fp.drop[node(x, y + 1)] == 0 &&
               fp.drop[node(x + 1, y + 1)] == 0;
    };
    for (int y = 0; y < nr; ++y)
        for (int x = 0; x < nc; ++x) {
            if (done[size_t(y * nc + x)] || fp.cut[size_t(y * nc + x)]) continue;
            if (!level(x, y)) {
                // (split along the diagonal that bends less)
                const float d1 = std::fabs(fp.drop[node(x, y)] - fp.drop[node(x + 1, y + 1)]), d2 = std::fabs(fp.drop[node(x + 1, y)] - fp.drop[node(x, y + 1)]);
                if (d1 <= d2) {
                    emit({node(x, y), node(x + 1, y), node(x + 1, y + 1)});
                    emit({node(x, y), node(x + 1, y + 1), node(x, y + 1)});
                } else {
                    emit({node(x, y), node(x + 1, y), node(x, y + 1)});
                    emit({node(x + 1, y), node(x + 1, y + 1), node(x, y + 1)});
                }
                continue;
            }
            int x1 = x;
            while (x1 + 1 < nc && !done[size_t(y * nc + x1 + 1)] && level(x1 + 1, y)) ++x1;
            int y1 = y;
            for (bool ok = true; ok && y1 + 1 < nr;) {
                for (int i = x; i <= x1; ++i)
                    if (done[size_t((y1 + 1) * nc + i)] || !level(i, y1 + 1)) ok = false;
                if (ok) ++y1;
            }
            for (int j = y; j <= y1; ++j)
                for (int i = x; i <= x1; ++i) done[size_t(j * nc + i)] = 1;
            emit({node(x, y), node(x1 + 1, y), node(x1 + 1, y1 + 1), node(x, y1 + 1)});
        }
}

} // namespace

void apply_depth_patch(Track& t, const DepthPatch& patch) {
    t.depth_objects.clear();
    t.depth_object.assign(t.placements.size(), -1);
    if (patch.placements != t.placements.size()) return;
    for (auto it = patch.faces.begin(); it != patch.faces.end();) {
        const int pl = std::get<0>(it->first);
        auto end = it;
        while (end != patch.faces.end() && std::get<0>(end->first) == pl) ++end;
        if (size_t(pl) < t.placements.size()) {
            Model m = t.objects[size_t(t.placements[size_t(pl)].object)];
            for (size_t pi = 0; pi < m.parts.size(); ++pi) {
                const Part from = m.parts[pi];
                Part& part = m.parts[pi];
                part.faces.clear();
                part.draw_order = {};
                for (size_t fi = 0; fi < from.faces.size(); ++fi) {
                    const auto f = patch.faces.find({pl, int(pi), int(fi)});
                    const Face& face = from.faces[fi];
                    if (f == patch.faces.end() || face.count != 4 || f->second.empty())
                        part.faces.push_back(face);
                    else
                        add_patched(part, from, face, f->second);
                }
            }
            m.lods = {};
            compute_bounds(m);
            for (Part& p : m.parts)
                for (Face& f : p.faces) f.strip = false;
            m.has_strips = false;
            m.flat = false;
            m.draw_class = -1;
            t.depth_object[size_t(pl)] = int(t.depth_objects.size());
            t.depth_objects.push_back(std::move(m));
        }
        it = end;
    }
}

} // namespace scr
