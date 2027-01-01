#include "core/track_edit.h"

#include "core/config_text.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <unordered_map>

namespace {
#include "depth_patches.inc"  // (made by CMake: kPatches, name and bytes of every src/core/depth/*.txt)
}

namespace scr {

// What a mesh operation added: each new vertex, and the part's vertices it was made from.
struct Born : std::vector<std::pair<uint16_t, std::vector<std::pair<uint16_t, float>>>> {};

namespace {

std::array<float, 3> turn(const Mat3& r, float x, float y, float z) {
    return {r.m[0][0] * x + r.m[0][1] * y + r.m[0][2] * z, r.m[1][0] * x + r.m[1][1] * y + r.m[1][2] * z,
            r.m[2][0] * x + r.m[2][1] * y + r.m[2][2] * z};
}
// (a rotation's inverse is its transpose)
std::array<float, 3> turn_back(const Mat3& r, float x, float y, float z) {
    return {r.m[0][0] * x + r.m[1][0] * y + r.m[2][0] * z, r.m[0][1] * x + r.m[1][1] * y + r.m[2][1] * z,
            r.m[0][2] * x + r.m[1][2] * y + r.m[2][2] * z};
}

constexpr float kPickRange = 30000.0f;  // corners further away than this are not picked
constexpr float kFanRange = 8000.0f;    // nor fanned out of a crowd
constexpr int kSlideSteps = 16;          // a texture slide (MeshOp::Slide): its steps to one of the model's

bool still_part(const Part& p) { return p.angles == std::array<int32_t, 3>{} && p.frames.empty(); }

std::array<int, 3> spot_of(const Part& part, const Vec3i16& v) {
    return {v.x + part.offset[0], v.y + part.offset[1], v.z + part.offset[2]};
}

Mat3 rotation_of(const Placement& p) { return placement_rotation(float(p.ax), float(p.ay), float(p.az)); }

float dist2(const std::array<float, 3>& a, const std::array<float, 3>& b) {
    const float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return dx * dx + dy * dy + dz * dz;
}

// std::lround for the marks' pixels, in line (a wireframe has millions).
inline int to_pixel(float v) { return int(double(v) + (v < 0 ? -0.5 : 0.5)); }

// Whether a point at 1/depth iz drawn at sx, sy is in sight: some pixel around it shows
// something no nearer than it (with a little slack: it lies on the surfaces drawn there).
bool in_sight(const Renderer* depth, float sx, float sy, float iz) {
    if (!depth) return true;
    const int x0 = int(std::floor(sx)), y0 = int(std::floor(sy));
    // (mostly the pixel itself says)
    if (depth->depth_at(x0, y0) <= iz * 1.03f) return true;
    for (int y = y0 - 1; y <= y0 + 1; ++y)
        for (int x = x0 - 1; x <= x0 + 1; ++x)
            if (depth->depth_at(x, y) <= iz * 1.03f) return true;
    return false;
}

} // namespace

bool TrackEdits::parse(const std::string& text, std::string* error) {
    std::istringstream in(text);
    std::string line;
    int number = 0;
    size_t copies = 0;
    auto fail = [&](const char* what) {
        if (error) *error = "line " + std::to_string(number) + ": " + what;
        return false;
    };
    while (std::getline(in, line)) {
        ++number;
        line = strip_comment(line);
        std::istringstream ls(line);
        std::string word;
        if (!(ls >> word)) continue;
        if (word == "track") {
            std::string name;
            size_t count = 0;
            if (!(ls >> name >> count)) return fail("expected: track <name> <placements>");
            if (!track.empty() && name != track) return fail("made for another track file");
            if (placements && count != placements) return fail("made for a track file with another number of placements");
            track = name;
            placements = count;
        } else if (word == "corner") {
            CornerKey k;
            std::array<float, 3> d{};
            if (!(ls >> k.placement >> k.spot[0] >> k.spot[1] >> k.spot[2] >> d[0] >> d[1] >> d[2]))
                return fail("expected: corner <placement> <x> <y> <z> <dx> <dy> <dz>");
            if (k.placement < 0 || (placements && size_t(k.placement) >= placements + copies)) return fail("no such placement");
            corners[k] = d;
        } else if (word == "tile") {
            MeshOp op;
            op.kind = MeshOp::Tile;
            if (!(ls >> op.placement)) return fail("expected: tile <placement>");
            if (op.placement < 0 || (placements && size_t(op.placement) >= placements + copies)) return fail("no such placement");
            ops.push_back(op);
        } else if (word == "turn") {
            MeshOp op;
            op.kind = MeshOp::Turn;
            if (!(ls >> op.placement >> op.at[0] >> op.at[1] >> op.at[2])) return fail("expected: turn <placement> <x> <y> <z>");
            if (op.placement < 0 || (placements && size_t(op.placement) >= placements + copies)) return fail("no such placement");
            ops.push_back(op);
        } else if (word == "copy") {
            MeshOp op;
            op.kind = MeshOp::Copy;
            if (!(ls >> op.placement >> op.at[0] >> op.at[1] >> op.at[2])) return fail("expected: copy <placement> <x> <y> <z>");
            if (op.placement < 0 || (placements && size_t(op.placement) >= placements + copies)) return fail("no such placement");
            ops.push_back(op);
            ++copies;
        } else if (word == "flat") {
            MeshOp op;
            op.kind = MeshOp::Flat;
            op.placement = -1;
            size_t n = 0;
            if (!(ls >> op.material >> op.tiles[0] >> op.tiles[1] >> op.quarters >> n) || n > 64)
                return fail("expected: flat <material> <across> <along> <quarters> <n> <x y z>...");
            op.points.resize(n);
            for (auto& q : op.points)
                if (!(ls >> q[0] >> q[1] >> q[2])) return fail("expected: flat ... <n> <x y z>...");
            if (std::string uv; ls >> uv) {
                if (uv != "uv") return fail("expected: flat ... <n> <x y z>... [uv <u v>...]");
                op.uvs.resize(n);
                for (auto& q : op.uvs)
                    if (!(ls >> q[0] >> q[1])) return fail("expected: flat ... uv <u v> for each corner");
            }
            op.tiles = {std::clamp(op.tiles[0], 1, 100), std::clamp(op.tiles[1], 1, 100)};
            op.quarters &= 3;
            ops.push_back(op);
            ++copies;
        } else if (word == "backs") {
            MeshOp op;
            op.kind = MeshOp::Backs;
            op.placement = -1;
            if (!(ls >> op.material)) return fail("expected: backs <material>");
            ops.push_back(op);
        } else if (word == "slide" || word == "uv") {
            MeshOp op;
            op.kind = MeshOp::Slide;
            std::array<int, 3> d{};
            if (!(ls >> op.placement >> op.part >> op.face >> op.at[0] >> op.at[1] >> op.at[2] >> d[0] >> d[1]))
                return fail("expected: slide <placement> <part> <face> <x> <y> <z> <du> <dv>");
            if (word == "uv") d = {d[0] * kSlideSteps, d[1] * kSlideSteps, 0};  // (whole steps)
            if (op.placement < 0 || (placements && size_t(op.placement) >= placements + copies)) return fail("no such placement");
            op.points = {d};
            ops.push_back(op);
        } else if (word == "split" || word == "point" || word == "hide") {
            MeshOp op;
            op.kind = word == "split" ? MeshOp::Split : word == "point" ? MeshOp::Point : MeshOp::Hide;
            if (!(ls >> op.placement >> op.part >> op.face) || (op.kind == MeshOp::Point && !(ls >> op.at[0] >> op.at[1] >> op.at[2])))
                return fail("expected: split|hide <placement> <part> <face>, or point ... <x> <y> <z>");
            if (op.placement < 0 || (placements && size_t(op.placement) >= placements + copies) || op.part < 0 || op.face < 0) return fail("no such face");
            ops.push_back(op);
        } else {
            return fail("unknown line");
        }
    }
    return true;
}

std::string TrackEdits::serialize() const {
    std::string s = "# Screamer HD track edits: corners of the placed objects moved (drawing only)\n"
                    "# corner <placement> <x y z in the object> <dx dy dz moved, world axes>\n";
    char buf[160];
    std::snprintf(buf, sizeof buf, "track %s %zu\n", track.c_str(), placements);
    s += buf;
    for (const MeshOp& op : ops) {
        if (op.kind == MeshOp::Tile) {
            s += "tile " + std::to_string(op.placement) + "\n";
            continue;
        }
        if (op.kind == MeshOp::Flat) {
            std::snprintf(buf, sizeof buf, "flat %d %d %d %d %zu", op.material, op.tiles[0], op.tiles[1], op.quarters, op.points.size());
            s += buf;
            for (const auto& q : op.points) {
                std::snprintf(buf, sizeof buf, " %d %d %d", q[0], q[1], q[2]);
                s += buf;
            }
            if (!op.uvs.empty()) {
                s += " uv";
                for (const auto& q : op.uvs) {
                    std::snprintf(buf, sizeof buf, " %d %d", q[0], q[1]);
                    s += buf;
                }
            }
            s += '\n';
            continue;
        }
        if (op.kind == MeshOp::Backs) {
            s += "backs " + std::to_string(op.material) + "\n";
            continue;
        }
        if (op.kind == MeshOp::Slide) {
            const std::array<int, 3> d = op.points.empty() ? std::array<int, 3>{} : op.points[0];
            std::snprintf(buf, sizeof buf, "slide %d %d %d %d %d %d %d %d\n", op.placement, op.part, op.face, op.at[0], op.at[1], op.at[2], d[0], d[1]);
            s += buf;
            continue;
        }
        if (op.kind == MeshOp::Copy || op.kind == MeshOp::Turn) {
            std::snprintf(buf, sizeof buf, "%s %d %d %d %d\n", op.kind == MeshOp::Copy ? "copy" : "turn", op.placement, op.at[0], op.at[1], op.at[2]);
            s += buf;
            continue;
        }
        std::snprintf(buf, sizeof buf, "%s %d %d %d", op.kind == MeshOp::Split ? "split" : op.kind == MeshOp::Point ? "point" : "hide", op.placement, op.part, op.face);
        s += buf;
        if (op.kind == MeshOp::Point) {
            std::snprintf(buf, sizeof buf, " %d %d %d", op.at[0], op.at[1], op.at[2]);
            s += buf;
        }
        s += '\n';
    }
    for (const auto& [k, d] : corners) {
        std::snprintf(buf, sizeof buf, "corner %d %d %d %d %g %g %g\n", k.placement, k.spot[0], k.spot[1], k.spot[2], double(d[0]),
                      double(d[1]), double(d[2]));
        s += buf;
    }
    return s;
}

bool TrackEdits::load(const std::string& path, std::string* error) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        if (error) *error = "cannot open " + path;
        return false;
    }
    std::stringstream ss;
    ss << f.rdbuf();
    return parse(ss.str(), error);
}

bool TrackEdits::save(const std::string& path) const {
    // (what a line is about, for its comment: the placement, with the corner or face if it says one)
    const auto about = [](const std::string& line) {
        const std::string word = first_words(line, 1);
        const int n = word == "track" ? 1 : word == "corner" ? 5 : word == "slide" ? 7 : word == "turn" || word == "copy" || word == "flat" ? 2 : 0;
        return first_words(line, n);
    };
    return save_config_text(path, serialize(), about, LineOrder::Fixed);
}

namespace {

int16_t to_short(double v) { return int16_t(std::clamp(std::lround(v), -32768l, 32766l)); }

// A new vertex: the mean of some of the part's, with their weights.
uint16_t add_vertex(Part& part, const std::vector<std::pair<uint16_t, float>>& from, Born& born) {
    double p[3]{}, uv[2]{};
    for (const auto& [v, w] : from) {
        p[0] += part.vertices[v].x * double(w);
        p[1] += part.vertices[v].y * double(w);
        p[2] += part.vertices[v].z * double(w);
        if (v < part.uvs.size()) {
            uv[0] += part.uvs[v][0] * double(w);
            uv[1] += part.uvs[v][1] * double(w);
        }
    }
    const uint16_t at = uint16_t(part.vertices.size());
    part.uvs.resize(part.vertices.size());
    if (!part.vertex_normals.empty()) part.vertex_normals.resize(part.vertices.size() + 1);
    part.vertices.push_back({to_short(p[0]), to_short(p[1]), to_short(p[2])});
    part.uvs.push_back({to_short(uv[0]), to_short(uv[1])});
    born.push_back({at, from});
    return at;
}

double dot3(const double* a, const double* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

// One operation on a model; what it added. False when there is no such face (or no room).
bool apply_op(Model& m, const MeshOp& op, Born& born, std::vector<int>* made = nullptr) {
    if (op.kind >= MeshOp::Copy || size_t(op.part) >= m.parts.size()) return false;
    Part& part = m.parts[size_t(op.part)];
    if (!still_part(part) || size_t(op.face) >= part.faces.size() || part.vertices.size() > 60000) return false;
    const Face f = part.faces[size_t(op.face)];
    const size_t n = f.count;
    if (op.kind == MeshOp::Hide) {
        // (a flat's faces come in pairs, front and back on the same corners: both go)
        if (const size_t twin = size_t(op.face) ^ 1; part.name == "flat" && twin < part.faces.size() && part.faces[twin].count == n && n >= 3) {
            const Face& t = part.faces[twin];
            bool same = true;
            for (size_t i = 0; i < n; ++i) same &= t.vtx[i] == f.vtx[n - 1 - i];
            if (same) part.faces[twin].count = 0;
        }
        part.faces[size_t(op.face)].count = 0;
        return true;
    }
    if (n < 3 || n > 6) return false;
    for (size_t i = 0; i < n; ++i)
        if (f.vtx[i] >= part.vertices.size()) return false;
    std::vector<Face> out;
    const auto child = [&](std::initializer_list<uint16_t> v) {
        Face c = f;
        c.count = uint8_t(v.size());
        c.vtx = {};
        size_t k = 0;
        for (const uint16_t i : v) c.vtx[k++] = i;
        out.push_back(c);
    };
    if (op.kind == MeshOp::Split) {
        std::vector<uint16_t> mid(n);
        std::vector<std::pair<uint16_t, float>> all;
        for (size_t i = 0; i < n; ++i) {
            mid[i] = add_vertex(part, {{f.vtx[i], 0.5f}, {f.vtx[(i + 1) % n], 0.5f}}, born);
            all.push_back({f.vtx[i], 1.0f / float(n)});
        }
        const uint16_t c = add_vertex(part, all, born);
        for (size_t i = 0; i < n; ++i) child({f.vtx[i], mid[i], c, mid[(i + n - 1) % n]});
    } else {
        // the triangle of the fan it lies in (nearest to), and its weights there
        const double q[3] = {double(op.at[0] - part.offset[0]), double(op.at[1] - part.offset[1]), double(op.at[2] - part.offset[2])};
        double best = -1e30;
        size_t tri = 1;
        double bw[3]{};
        for (size_t k = 1; k + 1 < n; ++k) {
            const Vec3i16 &a = part.vertices[f.vtx[0]], &b = part.vertices[f.vtx[k]], &c = part.vertices[f.vtx[k + 1]];
            const double u[3] = {double(b.x - a.x), double(b.y - a.y), double(b.z - a.z)}, v[3] = {double(c.x - a.x), double(c.y - a.y), double(c.z - a.z)};
            const double r[3] = {q[0] - a.x, q[1] - a.y, q[2] - a.z};
            const double uu = dot3(u, u), vv = dot3(v, v), uv = dot3(u, v), ru = dot3(r, u), rv = dot3(r, v), det = uu * vv - uv * uv;
            if (det <= 0) continue;
            const double s = (ru * vv - rv * uv) / det, t = (rv * uu - ru * uv) / det, w = 1 - s - t;
            const double least = std::min({s, t, w});
            if (least > best) {
                best = least;
                tri = k;
                bw[0] = w;
                bw[1] = s;
                bw[2] = t;
            }
        }
        if (best < -0.5) return false;
        double sum = 0;
        for (double& w : bw) sum += w = std::max(w, 0.0);
        const uint16_t idx[3] = {f.vtx[0], f.vtx[tri], f.vtx[tri + 1]};
        // on one of the face's own edges: the edge's two corners only
        int edge = -1;
        const size_t corner[3] = {0, tri, tri + 1};
        for (int k = 0; k < 3; ++k) {
            const size_t i = corner[(k + 1) % 3], j = corner[(k + 2) % 3];
            const bool own = (i + 1) % n == j || (j + 1) % n == i;
            if (own && bw[k] / sum < 0.04) {
                edge = int((i + 1) % n == j ? i : j);
                bw[k] = 0;
            }
        }
        if (edge >= 0) sum = bw[0] + bw[1] + bw[2];
        std::vector<std::pair<uint16_t, float>> from;
        for (int k = 0; k < 3; ++k)
            if (bw[k] > 0) from.push_back({idx[k], float(bw[k] / sum)});
        const uint16_t v = add_vertex(part, from, born);
        for (size_t i = 0; i < n; ++i)
            if (int(i) != edge) child({v, f.vtx[i], f.vtx[(i + 1) % n]});
    }
    part.draw_order = {};
    part.faces[size_t(op.face)] = out[0];
    if (made) *made = {op.face};
    for (size_t i = 1; i < out.size(); ++i) {
        if (made) made->push_back(int(part.faces.size()));
        part.faces.push_back(out[i]);
    }
    return true;
}

// Faces that were not cut up themselves but have a cut neighbour get its new corners on their
// edges, so that nothing opens when those move. origin: the edits' number of every face.
void conform(Part& part, size_t own_vertices, std::vector<int>& origin) {
    origin.resize(part.faces.size());
    for (size_t i = 0; i < origin.size(); ++i) origin[i] = int(i);
    if (part.vertices.size() == own_vertices) return;
    std::set<std::array<int, 3>> spots;
    for (size_t i = own_vertices; i < part.vertices.size(); ++i) spots.insert({part.vertices[i].x, part.vertices[i].y, part.vertices[i].z});
    const size_t faces = part.faces.size();
    for (size_t fi = 0; fi < faces; ++fi) {
        const Face f = part.faces[fi];
        if (f.count < 3) continue;
        std::vector<uint16_t> loop;
        int first_new = -1;
        for (size_t i = 0; i < f.count; ++i) {
            const uint16_t va = f.vtx[i], vb = f.vtx[(i + 1) % f.count];
            loop.push_back(va);
            const Vec3i16 a = part.vertices[va], b = part.vertices[vb];
            const double d[3] = {double(b.x - a.x), double(b.y - a.y), double(b.z - a.z)}, len2 = dot3(d, d);
            if (len2 < 16) continue;
            std::vector<std::pair<double, std::array<int, 3>>> on;
            for (const auto& s : spots) {
                const double r[3] = {double(s[0] - a.x), double(s[1] - a.y), double(s[2] - a.z)};
                const double t = dot3(r, d) / len2;
                if (t <= 0 || t >= 1) continue;
                if ((s[0] == a.x && s[1] == a.y && s[2] == a.z) || (s[0] == b.x && s[1] == b.y && s[2] == b.z)) continue;
                const double off[3] = {r[0] - d[0] * t, r[1] - d[1] * t, r[2] - d[2] * t};
                if (dot3(off, off) <= 2.0) on.push_back({t, s});
            }
            std::sort(on.begin(), on.end());
            for (const auto& [t, s] : on) {
                Born ignored;
                const uint16_t v = add_vertex(part, {{va, float(1 - t)}, {vb, float(t)}}, ignored);
                part.vertices[v] = {int16_t(s[0]), int16_t(s[1]), int16_t(s[2])};
                if (first_new < 0) first_new = int(loop.size());
                loop.push_back(v);
            }
        }
        if (first_new < 0) continue;
        std::rotate(loop.begin(), loop.begin() + first_new, loop.end());
        // (at most six corners to a face: the rest in further ones round the first corner)
        bool first = true;
        for (size_t k = 1; k + 1 < loop.size(); k += 4) {
            Face c = f;
            c.vtx = {};
            c.vtx[0] = loop[0];
            c.count = 1;
            for (size_t j = k; j < loop.size() && j <= k + 4; ++j) c.vtx[c.count++] = loop[j];
            if (first) {
                part.faces[fi] = c;
            } else {
                part.faces.push_back(c);
                origin.push_back(int(fi));
            }
            first = false;
        }
    }
}

// The track's placements: the file's, and after them the copies the pure edits make. Only for
// drawing (no cell lists them, and none counts as road).
size_t own_placements(const Track& t) { return t.own_placements ? t.own_placements : t.placements.size(); }

void make_copies(Track& t, const std::vector<MeshOp>& ops, bool pure) {
    t.own_placements = own_placements(t);
    t.placements.resize(t.own_placements);
    t.made_objects.clear();
    if (!pure) return;
    for (const MeshOp& op : ops) {
        if (op.kind == MeshOp::Flat) {
            // (nothing to make: an empty piece, so that those after keep their numbers)
            Placement p;
            Model m;
            if (!make_flat(t, op, p, m)) m = Model{};
            p.made = int(t.made_objects.size());
            t.made_objects.push_back(std::move(m));
            t.placements.push_back(p);
            continue;
        }
        if (op.kind != MeshOp::Copy || size_t(op.placement) >= t.placements.size()) continue;
        Placement p = t.placements[size_t(op.placement)];
        p.x += op.at[0];
        p.y += op.at[1];
        p.z += op.at[2];
        p.slot = 1;
        t.placements.push_back(p);
    }
}

// The welds with the copies' (their pieces').
std::vector<std::vector<VertexShift>> with_copies(const Track& t, std::vector<std::vector<VertexShift>> base, const std::vector<MeshOp>& ops) {
    base.resize(own_placements(t));
    for (const MeshOp& op : ops)
        if (op.kind == MeshOp::Copy && size_t(op.placement) < base.size() && base.size() < t.placements.size())
            base.push_back(std::vector<VertexShift>(base[size_t(op.placement)]));
        else if (op.kind == MeshOp::Flat && base.size() < t.placements.size())
            base.emplace_back();
    base.resize(t.placements.size());
    return base;
}

bool tiled(const Model& m, const std::vector<MeshOp>& ops, int placement) {
    bool t = m.draw_class > 0;
    for (const MeshOp& op : ops)
        if (op.kind == MeshOp::Tile && op.placement == placement) t = !t;
    return t;
}

// Turning about the origin by a vector: axis times thousandths of a degree.
Mat3 turn_matrix(const std::array<int, 3>& v) {
    double x = v[0], y = v[1], z = v[2];
    const double len = std::sqrt(x * x + y * y + z * z);
    Mat3 m{};
    if (len <= 0) {
        m.m[0][0] = m.m[1][1] = m.m[2][2] = 1;
        return m;
    }
    x /= len;
    y /= len;
    z /= len;
    const double a = len / 1000.0 * 3.14159265358979 / 180.0, c = std::cos(a), s = std::sin(a), t = 1 - c;
    const double r[3][3] = {{t * x * x + c, t * x * y - s * z, t * x * z + s * y}, {t * x * y + s * z, t * y * y + c, t * y * z - s * x}, {t * x * z - s * y, t * y * z + s * x, t * z * z + c}};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) m.m[i][j] = float(r[i][j]);
    return m;
}

// The texture coordinates of moved corners as the texture goes on over the faces, so that it
// repeats (or is cut off) instead of stretching. moves: per vertex, in the object's axes. What
// all of the piece is moved by moves the texture along.
// turned: the moves are what is left with the piece's turning taken back.
void tile_moved(Part& part, const std::vector<std::array<float, 3>>& moves, bool turned) {
    std::vector<char> used(part.vertices.size());
    for (const Face& f : part.faces)
        for (size_t i = 0; i < f.count; ++i) used[f.vtx[i]] = 1;
    const std::array<float, 3>* rest = nullptr;
    const auto size2 = [](const std::array<float, 3>& d) { return d[0] * d[0] + d[1] * d[1] + d[2] * d[2]; };
    for (size_t v = 0; v < moves.size(); ++v)
        if (used[v] && (!rest || size2(moves[v]) < size2(*rest) * 0.98f - 1.0f)) rest = &moves[v];  // (alike: the first)
    if (!rest) return;
    if (turned) {
        // (a turning taken back leaves all corners moved alike: what most of them are moved by)
        size_t most = 0;
        for (size_t v = 0; v < moves.size(); ++v) {
            if (!used[v]) continue;
            size_t n = 0;
            for (size_t o = 0; o < moves.size(); ++o)
                if (used[o] && dist2(moves[v], moves[o]) < 9.0f) ++n;
            if (n > most) {
                most = n;
                rest = &moves[v];
            }
        }
    }
    const auto uvs = part.uvs;
    std::vector<double> best(part.vertices.size(), 0.0);
    for (const Face& f : part.faces) {
        // the face's largest triangle: how the texture lies on it
        double area = 0, gu[3]{}, gv[3]{};
        for (size_t i = 0; i < f.count; ++i)
            for (size_t j = i + 1; j < f.count; ++j)
                for (size_t k = j + 1; k < f.count; ++k) {
                    const uint16_t ia = f.vtx[i], ib = f.vtx[j], ic = f.vtx[k];
                    if (std::max({ia, ib, ic}) >= uvs.size()) continue;
                    const Vec3i16 &a = part.vertices[ia], &b = part.vertices[ib], &c = part.vertices[ic];
                    const double p[3] = {double(b.x - a.x), double(b.y - a.y), double(b.z - a.z)}, q[3] = {double(c.x - a.x), double(c.y - a.y), double(c.z - a.z)};
                    const double pp = dot3(p, p), qq = dot3(q, q), pq = dot3(p, q), det = pp * qq - pq * pq;
                    if (det <= area) continue;
                    area = det;
                    const double du1 = uvs[ib][0] - uvs[ia][0], du2 = uvs[ic][0] - uvs[ia][0], dv1 = uvs[ib][1] - uvs[ia][1], dv2 = uvs[ic][1] - uvs[ia][1];
                    for (int n = 0; n < 3; ++n) {
                        // (the gradient in the triangle's plane)
                        const double rp = (p[n] * qq - q[n] * pq) / det, rq = (q[n] * pp - p[n] * pq) / det;
                        gu[n] = rp * du1 + rq * du2;
                        gv[n] = rp * dv1 + rq * dv2;
                    }
                }
        if (area <= 0) continue;
        for (size_t i = 0; i < f.count; ++i) {
            const uint16_t v = f.vtx[i];
            if (v >= uvs.size() || v >= moves.size() || area <= best[v]) continue;
            best[v] = area;
            const double d[3] = {double(moves[v][0] - (*rest)[0]), double(moves[v][1] - (*rest)[1]), double(moves[v][2] - (*rest)[2])};
            part.uvs[v] = {to_short(uvs[v][0] + dot3(gu, d)), to_short(uvs[v][1] + dot3(gv, d))};
        }
    }
}

// MeshOp::Backs on one part: for each face of the material, each face next to it across an edge
// (most nearly square to it) whose far edge no other face has gets the face again on that far
// edge, the same shape, facing the other way. New corners, so the texture is the face's.
int add_backs(Part& part, uint16_t material) {
    if (!still_part(part)) return 0;
    const size_t faces = part.faces.size();
    const auto has_edge = [&](size_t not_this, uint16_t a, uint16_t b) {
        for (size_t fi = 0; fi < part.faces.size(); ++fi) {
            const Face& g = part.faces[fi];
            if (fi == not_this || g.count < 3) continue;
            bool ha = false, hb = false;
            for (size_t i = 0; i < g.count; ++i) ha |= g.vtx[i] == a, hb |= g.vtx[i] == b;
            if (ha && hb) return true;
        }
        return false;
    };
    const auto same_spot = [&](uint16_t a, uint16_t b) {
        const Vec3i16 &p = part.vertices[a], &q = part.vertices[b];
        return p.x == q.x && p.y == q.y && p.z == q.z;
    };
    int made = 0;
    for (size_t fi = 0; fi < faces; ++fi) {
        const Face f = part.faces[fi];
        if (f.material != material || f.count != 4 || f.card) continue;
        // the face on one of its edges, the most nearly square to it, four corners
        int best = -1, edge = -1;
        double best_dot = 0.5;
        for (size_t gi = 0; gi < faces; ++gi) {
            const Face& g = part.faces[gi];
            if (gi == fi || g.count != 4) continue;
            for (int e = 0; e < 4; ++e) {
                const uint16_t a = f.vtx[size_t(e)], b = f.vtx[size_t((e + 1) % 4)];
                int ia = -1, ib = -1;
                for (int i = 0; i < 4; ++i) {
                    if (same_spot(g.vtx[size_t(i)], a)) ia = i;
                    if (same_spot(g.vtx[size_t(i)], b)) ib = i;
                }
                if (ia < 0 || ib < 0 || ((ia + 1) % 4 != ib && (ib + 1) % 4 != ia)) continue;
                const double d = std::fabs(double(f.normal[0]) * g.normal[0] + double(f.normal[1]) * g.normal[1] + double(f.normal[2]) * g.normal[2]) / (16384.0 * 16384.0);
                if (d < best_dot) best_dot = d, best = int(gi), edge = e;
            }
        }
        if (best < 0) continue;
        const Face g = part.faces[size_t(best)];
        // f's corners p, q on the edge, p2 and q2 after and before them; g's c, d across from p, q
        const uint16_t p = f.vtx[size_t(edge)], q = f.vtx[size_t((edge + 1) % 4)], q2 = f.vtx[size_t((edge + 2) % 4)], p2 = f.vtx[size_t((edge + 3) % 4)];
        int ip = -1, iq = -1;
        for (int i = 0; i < 4; ++i) {
            if (same_spot(g.vtx[size_t(i)], p)) ip = i;
            if (same_spot(g.vtx[size_t(i)], q)) iq = i;
        }
        const int step = (ip + 1) % 4 == iq ? -1 : 1;  // (from p away from q round g)
        const uint16_t c = g.vtx[size_t((ip + step + 4) % 4)], d = g.vtx[size_t((iq - step + 4) % 4)];
        if (has_edge(size_t(best), c, d)) continue;  // (something there already)
        const auto at = [&](uint16_t base, uint16_t from, uint16_t to) {
            const Vec3i16 &b = part.vertices[base], &x = part.vertices[from], &y = part.vertices[to];
            // (a quarter further down than the face: into the ground behind, no hairline left there)
            return Vec3i16{to_short(b.x + (y.x - x.x) * 1.25), to_short(b.y + (y.y - x.y) * 1.25), to_short(b.z + (y.z - x.z) * 1.25)};
        };
        if (part.vertices.size() + 4 > 60000) break;
        const uint16_t first = uint16_t(part.vertices.size());
        const Vec3i16 nv[4] = {part.vertices[c], part.vertices[d], at(d, q, q2), at(c, p, p2)};
        const uint16_t from[4] = {p, q, q2, p2};
        part.uvs.resize(part.vertices.size());
        if (!part.fine_uvs.empty()) part.fine_uvs.resize(part.vertices.size());
        for (int k = 0; k < 4; ++k) {
            part.vertices.push_back(nv[k]);
            part.uvs.push_back(from[k] < part.uvs.size() ? part.uvs[from[k]] : std::array<int16_t, 2>{});
            if (!part.fine_uvs.empty()) part.fine_uvs.push_back(from[k] < part.fine_uvs.size() ? part.fine_uvs[from[k]] : std::array<float, 2>{});
        }
        Face b = f;
        // (f's order p q q2 p2 at edge, edge+1, ...; the back the other way round)
        const uint16_t in_order[4] = {uint16_t(first + 0), uint16_t(first + 1), uint16_t(first + 2), uint16_t(first + 3)};
        std::array<uint16_t, 4> fwd{};
        for (int k = 0; k < 4; ++k) fwd[size_t((edge + k) % 4)] = in_order[k];
        for (int k = 0; k < 4; ++k) b.vtx[size_t(k)] = fwd[size_t(3 - k)];
        for (int k = 0; k < 3; ++k) b.normal[size_t(k)] = -f.normal[size_t(k)];
        const Vec3i16& a0 = part.vertices[b.vtx[0]];
        b.plane = int32_t(std::lround((double(b.normal[0]) * a0.x + double(b.normal[1]) * a0.y + double(b.normal[2]) * a0.z) / 16384.0));
        b.open_edges = 0x3f;
        b.strip = false;
        b.folded = false;
        const uint16_t index = uint16_t(part.faces.size());
        part.faces.push_back(b);
        for (auto& list : part.draw_order)
            if (std::find(list.begin(), list.end(), uint16_t(fi)) != list.end()) list.push_back(index);
        ++made;
    }
    return made;
}

// The models drawn for the placements the pure edits touch.
void make_depth_objects(Track& t, const TrackEdits& edits) {
    t.depth_objects.clear();
    t.depth_object.clear();
    t.depth_faces.clear();
    std::map<int, std::vector<const MeshOp*>> ops;
    for (const MeshOp& op : edits.ops)
        if (op.kind != MeshOp::Copy && op.placement >= 0 && size_t(op.placement) < t.placements.size()) ops[op.placement].push_back(&op);
    std::map<int, float> moved;  // the furthest a corner of it is moved
    for (const auto& [k, d] : edits.corners)
        if (k.placement >= 0 && size_t(k.placement) < t.placements.size())
            moved[k.placement] = std::max(moved[k.placement], std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]));
    for (const auto& kv : ops) moved[kv.first];
    for (size_t pl = 0; pl < t.placements.size(); ++pl)
        if (t.placements[pl].made >= 0) moved[int(pl)];
    std::vector<uint16_t> backs;
    for (const MeshOp& op : edits.ops)
        if (op.kind == MeshOp::Backs) backs.push_back(uint16_t(op.material * 16));
    if (!backs.empty())
        for (size_t pl = 0; pl < t.placements.size(); ++pl) {
            const Placement& p = t.placements[pl];
            if (p.made < 0 && (p.object < 0 || size_t(p.object) >= t.objects.size())) continue;
            bool has = false;
            for (const Part& part : base_model(t, pl).parts)
                for (const Face& f : part.faces) has |= f.count == 4 && std::find(backs.begin(), backs.end(), f.material) != backs.end();
            if (has) moved[int(pl)];
        }
    if (moved.empty()) return;
    t.depth_object.assign(t.placements.size(), -1);
    for (const auto& [pl, far] : moved) {
        const Placement& p = t.placements[size_t(pl)];
        if (p.made < 0 && (p.object < 0 || size_t(p.object) >= t.objects.size())) continue;
        Model m = base_model(t, size_t(pl));
        std::vector<size_t> own;
        for (const Part& part : m.parts) own.push_back(part.vertices.size());
        if (const auto it = ops.find(pl); it != ops.end())
            for (const MeshOp* op : it->second) {
                Born born;
                apply_op(m, *op, born);
            }
        std::vector<std::vector<int>> origin(m.parts.size());
        for (size_t i = 0; i < m.parts.size(); ++i) conform(m.parts[i], own[i], origin[i]);
        for (const uint16_t material : backs)
            for (Part& part : m.parts) add_backs(part, material);
        m.lods = {};
        compute_bounds(m);
        if (far > 0 && tiled(m, edits.ops, pl)) {
            const Mat3 r = rotation_of(p);
            std::vector<Mat3> turns;
            for (const MeshOp& op : edits.ops)
                if (op.kind == MeshOp::Turn && op.placement == pl) turns.push_back(turn_matrix(op.at));
            for (Part& part : m.parts) {
                if (!still_part(part)) continue;
                std::vector<std::array<float, 3>> moves(part.vertices.size());
                for (size_t v = 0; v < moves.size(); ++v) {
                    const auto s = spot_of(part, part.vertices[v]);
                    const auto w = turn(r, float(s[0]), float(s[1]), float(s[2]));
                    auto q = w;
                    if (const auto it = edits.corners.find({pl, s}); it != edits.corners.end())
                        for (size_t k = 0; k < 3; ++k) q[k] += it->second[k];
                    // (the turning taken back)
                    for (size_t k = turns.size(); k-- > 0;) q = turn_back(turns[k], q[0], q[1], q[2]);
                    moves[v] = turn_back(r, q[0] - w[0], q[1] - w[1], q[2] - w[2]);
                }
                tile_moved(part, moves, !turns.empty());
            }
        }
        if (const auto it = ops.find(pl); it != ops.end())
            for (const MeshOp* op : it->second) {
                if (op->kind != MeshOp::Slide || op->points.empty()) continue;
                for (size_t qi = 0; qi < m.parts.size(); ++qi) {
                    Part& part = m.parts[qi];
                    if ((op->part >= 0 && size_t(op->part) != qi) || !still_part(part)) continue;
                    std::vector<char> on(part.vertices.size(), op->face < 0);
                    if (op->face >= 0)
                        for (size_t fi = 0; fi < part.faces.size(); ++fi)
                            if (fi < origin[qi].size() && origin[qi][fi] == op->face)
                                for (size_t i = 0; i < part.faces[fi].count; ++i) on[part.faces[fi].vtx[i]] = 1;
                    part.uvs.resize(part.vertices.size());
                    if (part.fine_uvs.size() != part.vertices.size()) {
                        part.fine_uvs.resize(part.vertices.size());
                        for (size_t v = 0; v < part.vertices.size(); ++v) part.fine_uvs[v] = {float(part.uvs[v][0]), float(part.uvs[v][1])};
                    }
                    for (size_t v = 0; v < part.vertices.size(); ++v)
                        if (on[v] && spot_of(part, part.vertices[v]) == op->at) {
                            part.fine_uvs[v][0] += float(op->points[0][0]) / float(kSlideSteps);
                            part.fine_uvs[v][1] += float(op->points[0][1]) / float(kSlideSteps);
                            part.uvs[v] = {to_short(part.fine_uvs[v][0]), to_short(part.fine_uvs[v][1])};
                        }
                }
            }
        for (Part& part : m.parts) {
            if (part.radius >= 0) part.radius += far;
            if (!still_part(part)) continue;
            for (Face& f : part.faces) {
                if (f.count < 3) continue;
                const bool cut = std::any_of(f.vtx.begin(), f.vtx.begin() + f.count,
                                             [&](uint16_t v) { return v >= own[size_t(&part - m.parts.data())]; });
                bool shifted = false;
                for (size_t i = 0; i < f.count; ++i)
                    if (edits.corners.count({pl, spot_of(part, part.vertices[f.vtx[i]])})) shifted = true;
                if (cut || shifted) f.strip = false;
                if (!shifted) continue;
                // moved corners: each triangle by its own side (Face::folded), whose corners
                // must turn against the normal
                f.lists = 0xffff;
                f.folded = true;
                double sum[3]{};
                for (size_t k = 1; k + 1 < f.count; ++k) {
                    const Vec3i16 &a = part.vertices[f.vtx[0]], &b = part.vertices[f.vtx[k]], &c = part.vertices[f.vtx[k + 1]];
                    const double u[3] = {double(b.x - a.x), double(b.y - a.y), double(b.z - a.z)}, v[3] = {double(c.x - a.x), double(c.y - a.y), double(c.z - a.z)};
                    sum[0] += u[1] * v[2] - u[2] * v[1];
                    sum[1] += u[2] * v[0] - u[0] * v[2];
                    sum[2] += u[0] * v[1] - u[1] * v[0];
                }
                if (sum[0] * f.normal[0] + sum[1] * f.normal[1] + sum[2] * f.normal[2] > 0) std::reverse(f.vtx.begin(), f.vtx.begin() + f.count);
            }
        }
        if (m.radius >= 0) m.radius += far;
        m.flat = false;
        t.depth_object[size_t(pl)] = int(t.depth_objects.size());
        t.depth_objects.push_back(std::move(m));
        t.depth_faces.push_back(std::move(origin));
    }
}

} // namespace

std::string builtin_pure_edits(const std::string& track) {
    for (const auto& p : kPatches)
        if (track == p.name) return std::string(reinterpret_cast<const char*>(p.bytes), p.size);
    return {};
}

int write_missing_configs(const std::string& dir) {
    namespace fs = std::filesystem;
    int written = 0;
    for (const auto& p : kPatches) {
        const std::string name = p.name;
        if (name.empty()) continue;
        const fs::path to = name.rfind("MAP", 0) == 0 ? fs::path(dir) / "TRACKS" / (name + "_PURE.TXT") : fs::path(dir) / (name + ".TXT");
        std::error_code ec;
        if (fs::exists(to, ec) || ec) continue;
        fs::create_directories(to.parent_path(), ec);
        std::ofstream out(to, std::ios::binary);
        out.write(reinterpret_cast<const char*>(p.bytes), std::streamsize(p.size));
        out.close();
        if (out) ++written;
        else fs::remove(to, ec);  // (not half a file: it would be kept)
    }
    return written;
}

namespace {
// Whether a face is drawn as road (TrackMesh::kRoad: a road placement's face that faces up or
// down) or as a painted line (Face::strip).
bool is_road_face(const Model& m, const Placement& p, const Face& f) {
    if (f.count < 3) return false;
    if (f.strip) return true;
    if (p.slot != 0 && !m.has_strips) return false;
    const auto nw = turn(rotation_of(p), float(f.normal[0]) / 16384.0f, float(f.normal[1]) / 16384.0f, float(f.normal[2]) / 16384.0f);
    return nw[1] < -0.7f;  // (normals point into the object: facing up)
}
} // namespace

RoadEdits find_road_edits(const Track& t, const TrackEdits& edits) {
    RoadEdits out;
    out.ops.assign(edits.ops.size(), false);
    const size_t own = own_placements(t);
    // each placement's own (a copy's: the one it copies)
    std::vector<size_t> source(own);
    for (size_t i = 0; i < own; ++i) source[i] = i;
    for (const MeshOp& op : edits.ops)
        if (op.kind == MeshOp::Copy && size_t(op.placement) < source.size()) source.push_back(source[size_t(op.placement)]);
        else if (op.kind == MeshOp::Flat) source.push_back(source.size());
    std::map<int, Model> models;  // as the operations so far left them
    const auto model = [&](int pl) -> const Model* {
        if (pl < 0 || size_t(pl) >= source.size()) return nullptr;
        if (source[size_t(pl)] >= t.placements.size()) return nullptr;
        const Placement& p = t.placements[source[size_t(pl)]];
        if (p.made < 0 && (p.object < 0 || size_t(p.object) >= t.objects.size())) return nullptr;
        if (const auto it = models.find(pl); it != models.end()) return &it->second;
        return &models.emplace(pl, base_model(t, source[size_t(pl)])).first->second;
    };
    const auto any_road = [&](int pl) {
        const Model* m = model(pl);
        if (!m) return false;
        const Placement& p = t.placements[source[size_t(pl)]];
        for (const Part& part : m->parts)
            for (const Face& f : part.faces)
                if (is_road_face(*m, p, f)) return true;
        return false;
    };
    for (size_t i = 0; i < edits.ops.size(); ++i) {
        const MeshOp& op = edits.ops[i];
        if (op.kind >= MeshOp::Copy) {
            out.ops[i] = op.kind != MeshOp::Flat && op.kind != MeshOp::Backs && any_road(op.placement);
            continue;
        }
        const Model* cm = model(op.placement);
        if (!cm) continue;
        Model& m = models[op.placement];
        const Placement& p = t.placements[source[size_t(op.placement)]];
        if (size_t(op.part) < m.parts.size() && size_t(op.face) < m.parts[size_t(op.part)].faces.size())
            out.ops[i] = is_road_face(m, p, m.parts[size_t(op.part)].faces[size_t(op.face)]);
        Born born;
        apply_op(m, op, born);
    }
    for (const auto& [k, d] : edits.corners) {
        const Model* m = model(k.placement);
        if (!m) continue;
        const Placement& p = t.placements[source[size_t(k.placement)]];
        bool road = false, other = false;
        for (const Part& part : m->parts) {
            if (!still_part(part)) continue;
            for (const Face& f : part.faces) {
                bool here = false;
                for (size_t v = 0; v < f.count; ++v)
                    if (f.vtx[v] < part.vertices.size() && spot_of(part, part.vertices[f.vtx[v]]) == k.spot) here = true;
                if (!here || f.count < 3) continue;
                (is_road_face(*m, p, f) ? road : other) = true;
            }
        }
        if (road) out.corners.insert(k);
        if (road && other) out.edges.insert(k);
    }
    return out;
}

TrackEdits without_road_edits(const Track& t, const TrackEdits& edits, const RoadEdits& road) {
    TrackEdits out;
    out.track = edits.track;
    out.placements = edits.placements;
    const size_t own = own_placements(t);
    // the placements' numbers now (the copies left are numbered on afresh; -1: gone)
    std::vector<int> number(own);
    for (size_t i = 0; i < own; ++i) number[i] = int(i);
    int next = int(own);
    for (size_t i = 0; i < edits.ops.size(); ++i)
        if (edits.ops[i].kind == MeshOp::Flat) {
            number.push_back(next++);
        } else if (edits.ops[i].kind == MeshOp::Copy) {
            const bool keep = !road.ops[i] && size_t(edits.ops[i].placement) < number.size() && number[size_t(edits.ops[i].placement)] >= 0;
            number.push_back(keep ? next++ : -1);
        }
    const auto renumber = [&](int pl) { return pl >= 0 && size_t(pl) < number.size() ? number[size_t(pl)] : -1; };
    for (size_t i = 0; i < edits.ops.size(); ++i) {
        MeshOp op = edits.ops[i];
        if (op.kind == MeshOp::Flat || op.kind == MeshOp::Backs) {
            out.ops.push_back(op);
            continue;
        }
        op.placement = renumber(op.placement);
        if (road.ops[i] || op.placement < 0) continue;
        out.ops.push_back(op);
    }
    for (const auto& [k, d] : edits.corners) {
        CornerKey n = k;
        n.placement = renumber(k.placement);
        if (road.corners.count(k) || n.placement < 0) continue;
        out.corners[n] = d;
    }
    return out;
}

const Model& drawn_model(const Track& t, size_t placement) {
    const int d = placement < t.depth_object.size() ? t.depth_object[placement] : -1;
    return d >= 0 ? t.depth_objects[size_t(d)] : base_model(t, placement);
}

namespace {
using D3 = std::array<double, 3>;
D3 sub3(const D3& a, const D3& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
D3 cross3(const D3& a, const D3& b) { return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; }
double dot3d(const D3& a, const D3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
D3 unit3(const D3& a) {
    const double l = std::sqrt(dot3d(a, a));
    return l > 0 ? D3{a[0] / l, a[1] / l, a[2] / l} : D3{0, 0, 0};
}
} // namespace

bool make_flat(const Track& t, const MeshOp& op, Placement& placement, Model& model) {
    // the spots, each once
    std::vector<D3> pts;
    std::vector<size_t> from;  // (each one's place in op.points)
    for (size_t i = 0; i < op.points.size(); ++i) {
        const auto& q = op.points[i];
        const D3 d{double(q[0]), double(q[1]), double(q[2])};
        if (std::none_of(pts.begin(), pts.end(), [&](const D3& o) { return dot3d(sub3(o, d), sub3(o, d)) < 1.0; })) pts.push_back(d), from.push_back(i);
    }
    const bool mapped = op.uvs.size() == op.points.size();  // (the texture spots given)
    if (pts.size() < 3) return false;
    D3 mid{};
    for (const D3& q : pts)
        for (int k = 0; k < 3; ++k) mid[size_t(k)] += q[size_t(k)] / double(pts.size());
    const std::array<int, 3> origin{int(std::lround(mid[0])), int(std::lround(mid[1])), int(std::lround(mid[2]))};
    // its plane: the widest triangle of the spots says which way it faces
    D3 n{};
    double best = 0;
    for (size_t i = 0; i < pts.size(); ++i)
        for (size_t j = i + 1; j < pts.size(); ++j)
            for (size_t k = j + 1; k < pts.size(); ++k) {
                const D3 c = cross3(sub3(pts[j], pts[i]), sub3(pts[k], pts[i]));
                if (dot3d(c, c) > best) best = dot3d(c, c), n = c;
            }
    if (best < 1.0) return false;  // (all in a line)
    n = unit3(n);
    if (n[1] < -1e-6 || (std::fabs(n[1]) <= 1e-6 && (n[2] < 0 || (n[2] == 0 && n[0] < 0)))) n = {-n[0], -n[1], -n[2]};  // (up, or one way)
    // the texture's ways: across level on walls (along the longest edge on the ground), along downhill
    D3 u = cross3({0, 1, 0}, n);
    if (std::fabs(n[1]) > 0.9 || dot3d(u, u) < 1e-6) {
        double longest = 0;
        for (size_t i = 0; i < pts.size(); ++i)
            for (size_t j = i + 1; j < pts.size(); ++j) {
                D3 e = sub3(pts[j], pts[i]);
                const double along = dot3d(e, n);
                e = {e[0] - n[0] * along, e[1] - n[1] * along, e[2] - n[2] * along};
                if (dot3d(e, e) > longest) longest = dot3d(e, e), u = e;
            }
    }
    u = unit3(u);
    D3 v = cross3(n, u);
    if (v[1] > 0) v = {-v[0], -v[1], -v[2]};
    // round the middle by angle: one outline however the corners were picked
    std::vector<std::pair<double, size_t>> order;
    for (size_t i = 0; i < pts.size(); ++i) {
        const D3 d = sub3(pts[i], mid);
        order.push_back({std::atan2(dot3d(d, v), dot3d(d, u)), i});
    }
    std::sort(order.begin(), order.end());
    Part part;
    part.name = "flat";
    double lo[2]{1e30, 1e30}, hi[2]{-1e30, -1e30};
    std::vector<std::array<double, 2>> flat2;
    for (const auto& [a, i] : order) {
        const D3 d = sub3(pts[i], D3{double(origin[0]), double(origin[1]), double(origin[2])});
        if (std::fabs(d[0]) > 32000 || std::fabs(d[1]) > 32000 || std::fabs(d[2]) > 32000) return false;
        part.vertices.push_back({int16_t(std::lround(d[0])), int16_t(std::lround(d[1])), int16_t(std::lround(d[2]))});
        const std::array<double, 2> w{dot3d(d, u), dot3d(d, v)};
        flat2.push_back(w);
        for (int k = 0; k < 2; ++k) lo[k] = std::min(lo[k], w[size_t(k)]), hi[k] = std::max(hi[k], w[size_t(k)]);
    }
    for (const auto& w : flat2) {
        double s = (w[0] - lo[0]) / std::max(hi[0] - lo[0], 1.0), r = (w[1] - lo[1]) / std::max(hi[1] - lo[1], 1.0);
        for (int q = 0; q < (op.quarters & 3); ++q) {
            const double was = s;
            s = 1.0 - r;
            r = was;
        }
        part.uvs.push_back({int16_t(std::lround(s * 256.0 * op.tiles[0])), int16_t(std::lround(r * 256.0 * op.tiles[1]))});
    }
    if (mapped)
        for (size_t k = 0; k < order.size(); ++k) {
            const auto& uv = op.uvs[from[order[k].second]];
            part.fine_uvs.push_back({float(uv[0]) / float(kSlideSteps), float(uv[1]) / float(kSlideSteps)});
            part.uvs[k] = {to_short(part.fine_uvs.back()[0]), to_short(part.fine_uvs.back()[1])};
        }
    // the outline cut into triangles (an ear at a time), or one face when it is flat, convex and small enough
    const size_t m = flat2.size();
    double off = 0;
    for (size_t i = 0; i < m; ++i) off = std::max(off, std::fabs(dot3d(sub3(pts[order[i].second], mid), n)));
    const auto turn2 = [&](size_t a, size_t b, size_t c) {
        return (flat2[b][0] - flat2[a][0]) * (flat2[c][1] - flat2[a][1]) - (flat2[b][1] - flat2[a][1]) * (flat2[c][0] - flat2[a][0]);
    };
    // (convex: no corner turns back by more than a hair, the corners' rounding to whole units aside)
    bool convex = true;
    for (size_t i = 0; i < m; ++i) {
        const size_t j = (i + 1) % m, k = (i + 2) % m;
        const double la = std::hypot(flat2[j][0] - flat2[i][0], flat2[j][1] - flat2[i][1]), lb = std::hypot(flat2[k][0] - flat2[j][0], flat2[k][1] - flat2[j][1]);
        if (turn2(i, j, k) < -0.01 * la * lb) convex = false;
    }
    std::vector<std::vector<uint16_t>> polys;
    if (convex && m <= 6 && off < 2.0) {
        polys.emplace_back();
        for (size_t i = 0; i < m; ++i) polys.back().push_back(uint16_t(i));
    } else if (convex && off < 2.0) {
        // (a fan from the first corner, up to six corners a face)
        for (size_t i = 1; i + 1 < m; i += 4) {
            polys.emplace_back();
            polys.back().push_back(0);
            for (size_t k = i; k < m && k <= i + 4; ++k) polys.back().push_back(uint16_t(k));
        }
    } else {
        std::vector<size_t> left(m);
        for (size_t i = 0; i < m; ++i) left[i] = i;
        while (left.size() > 3) {
            bool cut = false;
            for (size_t i = 0; i < left.size() && !cut; ++i) {
                const size_t a = left[(i + left.size() - 1) % left.size()], b = left[i], c = left[(i + 1) % left.size()];
                if (turn2(a, b, c) <= 0) continue;
                bool inside = false;
                for (const size_t o : left)
                    if (o != a && o != b && o != c && turn2(a, b, o) >= 0 && turn2(b, c, o) >= 0 && turn2(c, a, o) >= 0) inside = true;
                if (inside) continue;
                polys.push_back({uint16_t(a), uint16_t(b), uint16_t(c)});
                left.erase(left.begin() + std::ptrdiff_t(i));
                cut = true;
            }
            if (!cut) break;
        }
        if (left.size() == 3) polys.push_back({uint16_t(left[0]), uint16_t(left[1]), uint16_t(left[2])});
    }
    const Material* mat = t.materials ? t.materials->find(uint16_t(op.material * 16)) : nullptr;
    for (const auto& poly : polys)
        for (int side = 0; side < 2; ++side) {
            Face f;
            f.material = uint16_t(op.material * 16);
            f.color = mat ? mat->color : 0;
            f.count = uint8_t(poly.size());
            f.up_lit = n[1] > 0.5;  // (ground, not a wall)
            // (the corners turn about the front, u then v; the normal points in)
            D3 c{};
            {
                const Vec3i16 &a = part.vertices[poly[0]], &b = part.vertices[poly[1]], &cc = part.vertices[poly[2]];
                c = cross3({double(b.x - a.x), double(b.y - a.y), double(b.z - a.z)}, {double(cc.x - a.x), double(cc.y - a.y), double(cc.z - a.z)});
            }
            const D3 front = unit3(c);
            const D3 out = side == 0 ? front : D3{-front[0], -front[1], -front[2]};
            for (size_t i = 0; i < poly.size(); ++i) f.vtx[i] = side == 0 ? poly[i] : poly[poly.size() - 1 - i];
            for (int k = 0; k < 3; ++k) f.normal[size_t(k)] = int32_t(std::lround(-out[size_t(k)] * 16384.0));
            const Vec3i16& a = part.vertices[f.vtx[0]];
            f.plane = int32_t(std::lround(-(out[0] * a.x + out[1] * a.y + out[2] * a.z)));
            part.faces.push_back(f);
        }
    if (part.faces.empty()) return false;
    for (auto& order_list : part.draw_order)
        for (size_t i = 0; i < part.faces.size(); ++i) order_list.push_back(uint16_t(i));
    model = Model{};
    model.parts.push_back(std::move(part));
    compute_bounds(model);
    placement = Placement{};
    placement.x = origin[0];
    placement.y = origin[1];
    placement.z = origin[2];
    placement.slot = 1;
    return true;
}

const Model& base_model(const Track& t, size_t placement) {
    const Placement& p = t.placements[placement];
    if (p.made >= 0 && size_t(p.made) < t.made_objects.size()) return t.made_objects[size_t(p.made)];
    return t.objects[size_t(p.object)];
}

void apply_track_edits(Track& t, const std::vector<std::vector<VertexShift>>& base, const TrackEdits& edits, bool pure) {
    ++t.geometry_version;
    make_copies(t, edits.ops, pure);
    if (pure) {
        make_depth_objects(t, edits);
    } else {
        t.depth_objects.clear();
        t.depth_object.clear();
        t.depth_faces.clear();
    }
    t.welds = with_copies(t, base, edits.ops);
    // the edits of each placement, by spot
    std::map<int, std::map<std::array<int, 3>, std::array<float, 3>>> by_placement;
    for (const auto& [k, d] : edits.corners)
        if (k.placement >= 0 && size_t(k.placement) < t.placements.size()) by_placement[k.placement][k.spot] = d;
    for (const auto& [pi, spots] : by_placement) {
        const Placement& p = t.placements[size_t(pi)];
        if (p.object < 0 || size_t(p.object) >= t.objects.size()) continue;
        const Model& m = drawn_model(t, size_t(pi));
        const Mat3 r = rotation_of(p);
        std::vector<VertexShift> moved;
        std::set<std::pair<uint16_t, uint16_t>> taken;
        for (size_t part_index = 0; part_index < m.parts.size(); ++part_index) {
            const Part& part = m.parts[part_index];
            if (!still_part(part)) continue;
            for (size_t vi = 0; vi < part.vertices.size(); ++vi) {
                const auto it = spots.find(spot_of(part, part.vertices[vi]));
                if (it == spots.end()) continue;
                const auto o = turn_back(r, it->second[0], it->second[1], it->second[2]);
                moved.push_back({uint16_t(part_index), uint16_t(vi), o[0], o[1], o[2]});
                taken.insert({uint16_t(part_index), uint16_t(vi)});
            }
        }
        auto& w = t.welds[size_t(pi)];
        w.erase(std::remove_if(w.begin(), w.end(), [&](const VertexShift& s) { return taken.count({s.part, s.vertex}) != 0; }), w.end());
        w.insert(w.end(), moved.begin(), moved.end());
    }
}

TrackEditor::TrackEditor(Track& track, std::vector<std::vector<VertexShift>> base, TrackEdits edits, bool pure)
    : track_(track), base_(std::move(base)), edits_(std::move(edits)), pure_(pure) {
    make_copies(track_, {}, false);
    base_.resize(track_.placements.size());
    edits_.placements = track_.placements.size();
    apply_track_edits(track_, base_, edits_, pure_);
    rebuild();
    // drop edits for corners the track does not have
    for (auto it = edits_.corners.begin(); it != edits_.corners.end();)
        it = index_.count(it->first) ? std::next(it) : edits_.corners.erase(it);
    apply_track_edits(track_, base_, edits_, pure_);
    find_gaps();
}

void TrackEditor::rebuild() {
    std::vector<std::vector<CornerKey>> picked;
    for (const auto& item : selection_) {
        picked.emplace_back();
        for (const int c : item) picked.back().push_back({corners_[size_t(c)].placement, corners_[size_t(c)].spot});
    }
    corners_.clear();
    index_.clear();
    corner_of_.assign(track_.placements.size(), {});
    rot_.resize(track_.placements.size());
    // the copies' slots: the ones they copy
    slot_.assign(track_.placements.size(), 1);
    {
        const size_t own = own_placements(track_);
        for (size_t i = 0; i < own && i < slot_.size(); ++i) slot_[i] = track_.placements[i].slot;
        size_t next = own;
        for (const MeshOp& op : edits_.ops)
            if (op.kind == MeshOp::Copy && next < slot_.size()) slot_[next++] = size_t(op.placement) < slot_.size() ? slot_[size_t(op.placement)] : 1;
            else if (op.kind == MeshOp::Flat && next < slot_.size()) slot_[next++] = 1;
    }
    road_piece_.assign(track_.placements.size(), 0);
    std::set<std::pair<int, int>> edge_set;
    for (size_t pi = 0; pi < track_.placements.size(); ++pi) {
        const Placement& p = track_.placements[pi];
        rot_[pi] = rotation_of(p);
        if (p.object < 0 || size_t(p.object) >= track_.objects.size()) continue;
        const Model& m = drawn_model(track_, pi);
        std::map<std::array<int, 3>, int> here;  // spot -> corner
        corner_of_[pi].resize(m.parts.size());
        for (size_t q = 0; q < m.parts.size(); ++q) corner_of_[pi][q].assign(m.parts[q].vertices.size(), -1);
        auto corner_at = [&](size_t part_index, uint16_t vi) {
            const Part& part = m.parts[part_index];
            const std::array<int, 3> spot = spot_of(part, part.vertices[vi]);
            auto [it, fresh] = here.try_emplace(spot, int(corners_.size()));
            if (fresh) {
                EditCorner c;
                c.placement = int(pi);
                c.spot = spot;
                const auto w = turn(rot_[pi], float(spot[0]), float(spot[1]), float(spot[2]));
                c.file = {w[0] + float(p.x), w[1] + float(p.y), w[2] + float(p.z)};
                corners_.push_back(c);
                index_[{int(pi), spot}] = it->second;
            }
            corner_of_[pi][part_index][vi] = it->second;
            auto& list = corners_[size_t(it->second)].vertices;
            const std::pair<uint16_t, uint16_t> ref{uint16_t(part_index), vi};
            if (std::find(list.begin(), list.end(), ref) == list.end()) list.push_back(ref);
            return it->second;
        };
        for (size_t part_index = 0; part_index < m.parts.size(); ++part_index) {
            const Part& part = m.parts[part_index];
            if (!still_part(part)) continue;
            for (size_t fi = 0; fi < part.faces.size(); ++fi) {
                const Face& f = part.faces[fi];
                const bool road = f.count >= 3 && road_face({int(pi), int(part_index), int(fi)});
                if (road) road_piece_[pi] = 1;
                for (int i = 0; i < f.count && i < 6; ++i) {
                    const uint16_t a = f.vtx[size_t(i)], b = f.vtx[size_t((i + 1) % f.count)];
                    if (a >= part.vertices.size() || b >= part.vertices.size()) continue;
                    const int ca = corner_at(part_index, a), cb = corner_at(part_index, b);
                    if ((f.open_edges >> i) & 1) corners_[size_t(ca)].open = corners_[size_t(cb)].open = true;
                    if (road) corners_[size_t(ca)].road = corners_[size_t(cb)].road = true;
                    if (ca != cb) edge_set.insert({std::min(ca, cb), std::max(ca, cb)});
                }
            }
        }
    }
    edges_.assign(edge_set.begin(), edge_set.end());
    // where the welding draws each corner (every vertex at the spot gets the same shift)
    auto_pos_.resize(corners_.size());
    const auto welds = with_copies(track_, base_, edits_.ops);
    std::vector<std::unordered_map<uint32_t, const VertexShift*>> shifts(welds.size());
    for (size_t pi = 0; pi < welds.size(); ++pi)
        for (const VertexShift& s : welds[pi]) shifts[pi][uint32_t(s.part) << 16 | s.vertex] = &s;
    for (size_t i = 0; i < corners_.size(); ++i) {
        const EditCorner& c = corners_[i];
        auto_pos_[i] = c.file;
        for (const auto& [part, vertex] : c.vertices) {
            const auto it = shifts[size_t(c.placement)].find(uint32_t(part) << 16 | vertex);
            if (it == shifts[size_t(c.placement)].end()) continue;
            const auto w = turn(rot_[size_t(c.placement)], it->second->dx, it->second->dy, it->second->dz);
            auto_pos_[i] = {c.file[0] + w[0], c.file[1] + w[1], c.file[2] + w[2]};
            break;
        }
    }
    selection_.clear();
    for (const auto& item : picked) {
        std::vector<int> now;
        for (const CornerKey& k : item)
            if (const auto it = index_.find(k); it != index_.end() && !(road_locked_ && corners_[size_t(it->second)].road)) now.push_back(it->second);
        if (!now.empty()) selection_.push_back(std::move(now));
    }
}

bool TrackEditor::road_face(const FaceRef& d) const {
    const size_t pi = size_t(d.placement);
    if (pi >= track_.placements.size()) return false;
    Placement p = track_.placements[pi];
    if (p.object < 0 || size_t(p.object) >= track_.objects.size()) return false;
    const Model& m = drawn_model(track_, pi);
    if (size_t(d.part) >= m.parts.size() || size_t(d.face) >= m.parts[size_t(d.part)].faces.size()) return false;
    Face f = m.parts[size_t(d.part)].faces[size_t(d.face)];
    if (f.count < 3) return false;
    if (pi < slot_.size()) p.slot = slot_[pi];
    // (the pure edits take the painted lines off the faces they cut up or move: the file's face says)
    const FaceRef o = source_face(d);
    const Model& om = base_model(track_, pi);
    if (size_t(o.part) < om.parts.size() && size_t(o.face) < om.parts[size_t(o.part)].faces.size() && om.parts[size_t(o.part)].faces[size_t(o.face)].strip)
        f.strip = true;
    return is_road_face(m, p, f);
}

void TrackEditor::set_road_locked(bool on) {
    road_locked_ = on;
    if (!on) return;
    for (auto& item : selection_)
        item.erase(std::remove_if(item.begin(), item.end(), [&](int c) { return corners_[size_t(c)].road; }), item.end());
    selection_.erase(std::remove_if(selection_.begin(), selection_.end(), [](const auto& item) { return item.empty(); }), selection_.end());
    // (a face of the selection is the drawn faces cut from it: any of them road)
    faces_.erase(std::remove_if(faces_.begin(), faces_.end(), [&](const FaceRef& f) { return road_piece(f.placement) && face_is_road(f); }), faces_.end());
}

bool TrackEditor::face_is_road(const FaceRef& f) const {
    const Model& m = drawn_model(track_, size_t(f.placement));
    if (size_t(f.part) >= m.parts.size()) return false;
    for (size_t fi = 0; fi < m.parts[size_t(f.part)].faces.size(); ++fi)
        if (source_face({f.placement, f.part, int(fi)}).face == f.face && road_face({f.placement, f.part, int(fi)})) return true;
    return false;
}

std::vector<std::pair<int, int>> TrackEditor::faces_of(int corner) const {
    std::vector<std::pair<int, int>> out;
    if (corner < 0 || size_t(corner) >= corners_.size()) return out;
    const EditCorner& c = corners_[size_t(corner)];
    const Model& m = drawn_model(track_, size_t(c.placement));
    for (const auto& [part, vertex] : c.vertices) {
        if (part >= m.parts.size()) continue;
        const auto& faces = m.parts[part].faces;
        for (size_t fi = 0; fi < faces.size(); ++fi)
            if (faces[fi].count >= 3 && std::find(faces[fi].vtx.begin(), faces[fi].vtx.begin() + faces[fi].count, vertex) != faces[fi].vtx.begin() + faces[fi].count)
                out.push_back({int(part), int(fi)});
    }
    return out;
}

std::vector<TrackEditor::Mark> TrackEditor::marks(const Camera& cam, const Framebuffer& fb, const Renderer* depth, float mx, float my) const {
    const ScreenProjection project(cam, fb);
    const int unit = std::max(1, fb.height() / 360);
    std::vector<Mark> out;
    for (size_t i = 0; i < corners_.size(); ++i) {
        if (road_locked_ && corners_[i].road) continue;
        const auto p = position(int(i));
        if (std::fabs(p[0] - cam.x) > kPickRange || std::fabs(p[2] - cam.z) > kPickRange) continue;
        Mark k;
        if (!project(p[0], p[1], p[2], k.cx, k.cy, k.iz)) continue;
        if (k.cx < -64 || k.cy < -64 || k.cx > float(fb.width() + 64) || k.cy > float(fb.height() + 64)) continue;
        k.corner = int(i);
        k.x = k.cx;
        k.y = k.cy;
        k.seen = in_sight(depth, k.cx, k.cy, k.iz);
        out.push_back(k);
    }
    // crowds: marks in sight on one spot (as good as), near the mouse or the middle of the screen
    const float reach = float(fb.height()) / 8.0f, sep = float(2 * unit + 4);
    const float mid_x = float(fb.width()) * 0.5f, mid_y = float(fb.height()) * 0.5f;
    std::vector<size_t> near;
    for (size_t i = 0; i < out.size(); ++i) {
        const Mark& k = out[i];
        const auto p = position(k.corner);
        if (std::fabs(p[0] - cam.x) > kFanRange || std::fabs(p[1] - cam.y) > kFanRange || std::fabs(p[2] - cam.z) > kFanRange) continue;
        if (k.seen && (std::hypot(k.cx - mx, k.cy - my) < reach || std::hypot(k.cx - mid_x, k.cy - mid_y) < reach)) near.push_back(i);
    }
    std::sort(near.begin(), near.end(), [&](size_t a, size_t b) { return out[a].cx < out[b].cx; });
    std::vector<size_t> up(near.size());
    for (size_t i = 0; i < up.size(); ++i) up[i] = i;
    const auto root = [&](size_t i) {
        while (up[i] != i) i = up[i] = up[up[i]];
        return i;
    };
    for (size_t i = 0; i < near.size(); ++i)
        for (size_t j = i + 1; j < near.size() && out[near[j]].cx - out[near[i]].cx <= sep; ++j)
            if (std::fabs(out[near[j]].cy - out[near[i]].cy) <= sep) up[root(j)] = root(i);
    std::map<size_t, std::vector<size_t>> crowds;
    for (size_t i = 0; i < near.size(); ++i) crowds[root(i)].push_back(near[i]);
    for (auto& [r, crowd] : crowds) {
        if (crowd.size() < 2) continue;
        std::sort(crowd.begin(), crowd.end(), [&](size_t a, size_t b) { return out[a].corner < out[b].corner; });
        float cx = 0, cy = 0;
        for (const size_t i : crowd) cx += out[i].cx, cy += out[i].cy;
        cx /= float(crowd.size());
        cy /= float(crowd.size());
        const float n = float(crowd.size());
        const float radius = std::max(float(10 * unit), n * float(3 * unit + 3) / 6.2831853f);
        for (size_t j = 0; j < crowd.size(); ++j) {
            const float a = -1.5707963f + 6.2831853f * float(j) / n;
            Mark& k = out[crowd[j]];
            k.x = cx + radius * std::cos(a);
            k.y = cy + radius * std::sin(a);
            k.fanned = int(j);
        }
    }
    return out;
}

std::string TrackEditor::dump_selection(float near) const {
    std::set<int> picked;
    for (const auto& item : selection_)
        for (const int c : item) picked.insert(c);
    for (const FaceRef& f : faces_)
        for (size_t i = 0; i < corners_.size(); ++i)
            if (corners_[i].placement == f.placement) {
                // (the face's corners: those of its vertices)
                const Model& m = drawn_model(track_, size_t(f.placement));
                if (size_t(f.part) >= m.parts.size() || size_t(f.face) >= m.parts[size_t(f.part)].faces.size()) continue;
                const Face& face = m.parts[size_t(f.part)].faces[size_t(f.face)];
                for (const auto& [part, vertex] : corners_[i].vertices)
                    if (part == f.part && std::find(face.vtx.begin(), face.vtx.begin() + face.count, vertex) != face.vtx.begin() + face.count) picked.insert(int(i));
            }
    std::set<int> pieces;
    for (const int c : picked) pieces.insert(corners_[size_t(c)].placement);
    // (and the pieces next to them)
    const float nn = near * near;
    for (size_t i = 0; i < corners_.size(); ++i) {
        if (pieces.count(corners_[i].placement)) continue;
        const auto p = position(int(i));
        for (const int c : picked) {
            const auto q = position(c);
            const float dx = p[0] - q[0], dy = p[1] - q[1], dz = p[2] - q[2];
            if (dx * dx + dy * dy + dz * dz <= nn) {
                pieces.insert(corners_[i].placement);
                break;
            }
        }
    }
    std::ostringstream o;
    o << "# selection of " << edits_.track << (pure_ ? " (DEPTH PURE)" : " (DEPTH ORIGINAL)") << ": " << picked.size() << " corners picked, " << pieces.size() << " pieces\n";
    o << "# piece <placement> object <n> made <flat or -1> at <x y z> turn <ax ay az>\n";
    o << "# corner <id> piece <placement> spot <x y z> now <x y z> file <x y z> edited <0/1> picked <0/1> open <0/1>\n";
    o << "# face <placement> <part> <face> material <m> corners <ids> (- for a vertex of a moving part)\n";
    for (const int pi : pieces) {
        const Placement& pl = track_.placements[size_t(pi)];
        o << "piece " << pi << " object " << pl.object << " made " << pl.made << " at " << pl.x << ' ' << pl.y << ' ' << pl.z << " turn " << pl.ax << ' ' << pl.ay << ' ' << pl.az << '\n';
        std::map<std::pair<int, int>, int> of;  // (part, vertex) -> corner
        for (size_t i = 0; i < corners_.size(); ++i) {
            const EditCorner& c = corners_[i];
            if (c.placement != pi) continue;
            for (const auto& [part, vertex] : c.vertices) of[{part, vertex}] = int(i);
            const auto p = position(int(i));
            char line[256];
            std::snprintf(line, sizeof line, "corner %zu piece %d spot %d %d %d now %.2f %.2f %.2f file %.2f %.2f %.2f edited %d picked %d open %d\n", i, pi, c.spot[0], c.spot[1], c.spot[2], p[0], p[1], p[2],
                          c.file[0], c.file[1], c.file[2], edits_.corners.count({c.placement, c.spot}) ? 1 : 0, picked.count(int(i)) ? 1 : 0, c.open ? 1 : 0);
            o << line;
        }
        const Model& m = drawn_model(track_, size_t(pi));
        for (size_t part = 0; part < m.parts.size(); ++part)
            for (size_t fi = 0; fi < m.parts[part].faces.size(); ++fi) {
                const Face& f = m.parts[part].faces[fi];
                if (f.count < 3) continue;
                o << "face " << pi << ' ' << part << ' ' << fi << " material " << f.material << " corners";
                for (size_t k = 0; k < f.count; ++k) {
                    const auto it = of.find({int(part), int(f.vtx[k])});
                    if (it == of.end()) o << " -";
                    else o << ' ' << it->second;
                }
                o << '\n';
            }
    }
    return o.str();
}

std::array<float, 3> TrackEditor::position(int corner) const {
    const EditCorner& c = corners_[size_t(corner)];
    if (const auto it = edits_.corners.find({c.placement, c.spot}); it != edits_.corners.end())
        return {c.file[0] + it->second[0], c.file[1] + it->second[1], c.file[2] + it->second[2]};
    return auto_pos_[size_t(corner)];
}

int TrackEditor::pick_corner(const Camera& cam, const Framebuffer& fb, const Renderer* depth, float mx, float my, float radius) const {
    int best = -1, best_hidden = -1;
    float bd = radius * radius, bdh = radius * radius, best_iz = 0, best_iz_h = 0;
    for (const Mark& k : marks(cam, fb, depth, mx, my)) {
        const int i = k.corner;
        const float sx = k.x, sy = k.y, iz = k.iz;
        const float d = (sx - mx) * (sx - mx) + (sy - my) * (sy - my);
        // (several corners at one spot of the screen: the nearest to the eye)
        const bool seen = k.seen;
        float& b = seen ? bd : bdh;
        float& biz = seen ? best_iz : best_iz_h;
        int& who = seen ? best : best_hidden;
        if (d < b - 0.5f || (d <= b + 0.5f && iz > biz)) {
            b = d;
            biz = iz;
            who = i;
        }
    }
    return best >= 0 ? best : best_hidden;
}

int TrackEditor::pick_edge(const Camera& cam, const Framebuffer& fb, const Renderer* depth, float mx, float my, float radius) const {
    const ScreenProjection project(cam, fb);
    int best = -1, best_hidden = -1;
    float bd = radius * radius, bdh = radius * radius;
    for (size_t e = 0; e < edges_.size(); ++e) {
        if (road_locked_ && (corners_[size_t(edges_[e].first)].road || corners_[size_t(edges_[e].second)].road)) continue;
        const auto a = position(edges_[e].first), b = position(edges_[e].second);
        if (std::fabs(a[0] - cam.x) > kPickRange || std::fabs(a[2] - cam.z) > kPickRange) continue;
        float ax, ay, az, bx, by, bz;
        if (!project(a[0], a[1], a[2], ax, ay, az) || !project(b[0], b[1], b[2], bx, by, bz)) continue;
        const float vx = bx - ax, vy = by - ay, len2 = vx * vx + vy * vy;
        const float t = len2 > 0 ? std::clamp(((mx - ax) * vx + (my - ay) * vy) / len2, 0.0f, 1.0f) : 0.0f;
        const float px = ax + vx * t, py = ay + vy * t, d = (px - mx) * (px - mx) + (py - my) * (py - my);
        const bool seen = in_sight(depth, px, py, az + (bz - az) * t);
        if (seen && d < bd) {
            bd = d;
            best = int(e);
        } else if (!seen && d < bdh) {
            bdh = d;
            best_hidden = int(e);
        }
    }
    return best >= 0 ? best : best_hidden;
}

FaceRef TrackEditor::source_face(const FaceRef& f) const {
    const int d = size_t(f.placement) < track_.depth_object.size() ? track_.depth_object[size_t(f.placement)] : -1;
    if (d < 0) return f;
    const auto& origin = track_.depth_faces[size_t(d)];
    if (size_t(f.part) >= origin.size() || size_t(f.face) >= origin[size_t(f.part)].size()) return f;
    return {f.placement, f.part, origin[size_t(f.part)][size_t(f.face)]};
}

FaceRef TrackEditor::pick_face(const Camera& cam, const Framebuffer& fb, float mx, float my, bool drawn) const {
    const ScreenProjection project(cam, fb);
    FaceRef best;
    float best_iz = 0;
    std::vector<std::array<float, 3>> scr;
    std::vector<char> ok;
    std::vector<char> edited(track_.placements.size(), 0);  // (the others' corners are where the welding has them)
    for (const auto& kv : edits_.corners)
        if (size_t(kv.first.placement) < edited.size()) edited[size_t(kv.first.placement)] = 1;
    for (size_t pi = 0; pi < track_.placements.size(); ++pi) {
        const Placement& p = track_.placements[pi];
        if (p.object < 0 || size_t(p.object) >= track_.objects.size()) continue;
        if (std::fabs(float(p.x) - cam.x) > kPickRange || std::fabs(float(p.z) - cam.z) > kPickRange) continue;
        const Model& m = drawn_model(track_, pi);
        for (size_t qi = 0; qi < m.parts.size(); ++qi) {
            const Part& part = m.parts[qi];
            if (!still_part(part)) continue;
            scr.assign(part.vertices.size(), {});
            ok.assign(part.vertices.size(), 0);
            std::vector<std::array<float, 3>> world(part.vertices.size());
            if (pi >= corner_of_.size() || qi >= corner_of_[pi].size() || corner_of_[pi][qi].size() != part.vertices.size()) continue;
            float left = 1e30f, right = -1e30f, top = 1e30f, bottom = -1e30f;
            bool behind = false;
            for (size_t vi = 0; vi < part.vertices.size(); ++vi) {
                const int corner = corner_of_[pi][qi][vi];
                if (corner < 0) continue;
                world[vi] = edited[pi] ? position(corner) : auto_pos_[size_t(corner)];
                ok[vi] = 1 + char(project(world[vi][0], world[vi][1], world[vi][2], scr[vi][0], scr[vi][1], scr[vi][2]));
                if (ok[vi] < 2) behind = true;
                else left = std::min(left, scr[vi][0]), right = std::max(right, scr[vi][0]), top = std::min(top, scr[vi][1]), bottom = std::max(bottom, scr[vi][1]);
            }
            // (all of it in front of the eye, and the mouse beside it)
            if (!behind && (mx < left - 1 || mx > right + 1 || my < top - 1 || my > bottom + 1)) continue;
            for (size_t fi = 0; fi < part.faces.size(); ++fi) {
                const Face& f = part.faces[fi];
                for (size_t k = 1; k + 1 < f.count; ++k) {
                    const uint16_t a = f.vtx[0], b = f.vtx[k], c = f.vtx[k + 1];
                    if (a >= ok.size() || b >= ok.size() || c >= ok.size() || !ok[a] || !ok[b] || !ok[c]) continue;
                    // only the side that is drawn
                    const auto &wa = world[a], &wb = world[b], &wc = world[c];
                    const std::array<float, 3> u{wb[0] - wa[0], wb[1] - wa[1], wb[2] - wa[2]}, v{wc[0] - wa[0], wc[1] - wa[1], wc[2] - wa[2]};
                    const std::array<float, 3> e{wa[0] - cam.x, wa[1] - cam.y, wa[2] - cam.z};
                    std::array<float, 3> n = turn(rot_[pi], float(f.normal[0]), float(f.normal[1]), float(f.normal[2]));
                    const std::array<float, 3> x{u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]};
                    if (f.folded) n = {-x[0], -x[1], -x[2]};
                    if (e[0] * n[0] + e[1] * n[1] + e[2] * n[2] < 0) continue;
                    if (ok[a] < 2 || ok[b] < 2 || ok[c] < 2) {
                        // (a corner behind the eye: where the line of sight meets the plane)
                        const Mat3 view = view_matrix(cam);
                        const float scale = float(fb.height()) / 200.0f;
                        const float px = (float(fb.width()) * 0.5f - mx) / (cam.focal * fb.unit_x()), py = (cam.center_y * scale - my) / (cam.focal * scale);
                        // (camera space: x = px d, y = py d, z = 128 - d)
                        const auto dir = turn_back(view, px, py, -1.0f), from = turn_back(view, 0, 0, 128.0f);
                        const float den = dir[0] * x[0] + dir[1] * x[1] + dir[2] * x[2];
                        if (std::fabs(den) < 1e-9f) continue;
                        const float d = ((e[0] - from[0]) * x[0] + (e[1] - from[1]) * x[1] + (e[2] - from[2]) * x[2]) / den;
                        if (d < 144.0f) continue;
                        const std::array<float, 3> r{from[0] + dir[0] * d - e[0], from[1] + dir[1] * d - e[1], from[2] + dir[2] * d - e[2]};
                        const float uu = u[0] * u[0] + u[1] * u[1] + u[2] * u[2], vv = v[0] * v[0] + v[1] * v[1] + v[2] * v[2],
                                    uv = u[0] * v[0] + u[1] * v[1] + u[2] * v[2], ru = r[0] * u[0] + r[1] * u[1] + r[2] * u[2],
                                    rv = r[0] * v[0] + r[1] * v[1] + r[2] * v[2], det = uu * vv - uv * uv;
                        if (det <= 0) continue;
                        const float s = (ru * vv - rv * uv) / det, t = (rv * uu - ru * uv) / det;
                        if (s < 0 || t < 0 || s + t > 1) continue;
                        if (1.0f / d > best_iz) {
                            best_iz = 1.0f / d;
                            best = {int(pi), int(qi), int(fi)};
                        }
                        continue;
                    }
                    const auto &sa = scr[a], &sb = scr[b], &sc = scr[c];
                    const float area = (sb[0] - sa[0]) * (sc[1] - sa[1]) - (sb[1] - sa[1]) * (sc[0] - sa[0]);
                    if (std::fabs(area) < 1e-6f) continue;
                    const float w0 = ((sb[0] - mx) * (sc[1] - my) - (sb[1] - my) * (sc[0] - mx)) / area;
                    const float w1 = ((sc[0] - mx) * (sa[1] - my) - (sc[1] - my) * (sa[0] - mx)) / area;
                    const float w2 = 1 - w0 - w1;
                    if (w0 < 0 || w1 < 0 || w2 < 0) continue;
                    const float iz = w0 * sa[2] + w1 * sb[2] + w2 * sc[2];
                    if (iz > best_iz) {
                        best_iz = iz;
                        best = {int(pi), int(qi), int(fi)};
                    }
                }
            }
        }
    }
    if (best.placement >= 0 && road_locked_ && road_face(best)) return {};
    return best.placement < 0 || drawn ? best : source_face(best);
}

void TrackEditor::select_face(const FaceRef& f, bool add) {
    if (!add) clear_selection();
    if (const auto it = std::find(faces_.begin(), faces_.end(), f); it != faces_.end()) faces_.erase(it);
    else faces_.push_back(f);
    // the faces' corners, an item each
    selection_.clear();
    for (const FaceRef& r : faces_) {
        const Model& m = drawn_model(track_, size_t(r.placement));
        if (size_t(r.part) >= m.parts.size()) continue;
        const Part& part = m.parts[size_t(r.part)];
        std::vector<int> item;
        for (size_t fi = 0; fi < part.faces.size(); ++fi) {
            if (source_face({r.placement, r.part, int(fi)}).face != r.face) continue;
            for (size_t i = 0; i < part.faces[fi].count; ++i)
                if (const auto it = index_.find({r.placement, spot_of(part, part.vertices[part.faces[fi].vtx[i]])}); it != index_.end())
                    if (std::find(item.begin(), item.end(), it->second) == item.end() && !(road_locked_ && corners_[size_t(it->second)].road))
                        item.push_back(it->second);
        }
        if (!item.empty()) selection_.push_back(item);
    }
}

std::set<int> TrackEditor::picked_pieces() const {
    std::set<int> pieces;
    for (const auto& item : selection_)
        for (const int c : item)
            if (!(road_locked_ && road_piece(corners_[size_t(c)].placement))) pieces.insert(corners_[size_t(c)].placement);
    return pieces;
}

bool TrackEditor::select_piece() {
    const std::set<int> pieces = picked_pieces();
    if (pieces.empty()) return false;
    select_pieces(pieces);
    return true;
}

void TrackEditor::select_pieces(const std::set<int>& pieces) {
    clear_selection();
    for (const int p : pieces) {
        const Model& m = drawn_model(track_, size_t(p));
        for (size_t qi = 0; qi < m.parts.size(); ++qi) {
            if (!still_part(m.parts[qi])) continue;
            for (size_t fi = 0; fi < m.parts[qi].faces.size(); ++fi) {
                if (m.parts[qi].faces[fi].count < 3) continue;
                const FaceRef f = source_face({p, int(qi), int(fi)});
                if (std::find(faces_.begin(), faces_.end(), f) == faces_.end()) faces_.push_back(f);
            }
        }
        std::vector<int> item;
        for (size_t i = 0; i < corners_.size(); ++i)
            if (corners_[i].placement == p && !(road_locked_ && corners_[i].road)) item.push_back(int(i));
        selection_.push_back(item);
    }
}

bool TrackEditor::toggle_tiling(bool& now) {
    const std::set<int> pieces = picked_pieces();
    if (!pure_ || pieces.empty()) return false;
    const State before = state();
    const auto is = [&](int p) { return tiled(base_model(track_, size_t(p)), edits_.ops, p); };
    now = !is(*pieces.begin());
    for (const int p : pieces)
        if (is(p) != now) edits_.ops.push_back({MeshOp::Tile, p, 0, 0, {}});
    remember(before);
    commit();
    return true;
}

// The drawn vertices a Slide operation moves the texture of: (part, vertex).
std::vector<std::pair<int, int>> TrackEditor::slid_vertices(const MeshOp& op) const {
    std::vector<std::pair<int, int>> out;
    if (op.placement < 0 || size_t(op.placement) >= track_.placements.size()) return out;
    const Model& m = drawn_model(track_, size_t(op.placement));
    for (size_t qi = 0; qi < m.parts.size(); ++qi) {
        const Part& part = m.parts[qi];
        if ((op.part >= 0 && size_t(op.part) != qi) || !still_part(part)) continue;
        std::vector<char> on(part.vertices.size(), op.face < 0);
        if (op.face >= 0)
            for (size_t fi = 0; fi < part.faces.size(); ++fi)
                if (source_face({op.placement, int(qi), int(fi)}).face == op.face)
                    for (size_t i = 0; i < part.faces[fi].count; ++i) on[part.faces[fi].vtx[i]] = 1;
        for (size_t v = 0; v < part.vertices.size(); ++v)
            if (on[v] && spot_of(part, part.vertices[v]) == op.at) out.push_back({int(qi), int(v)});
    }
    return out;
}

// One more slide of the texture (in kSlideSteps of a step) at the vertices op names, added to the
// slide that already moves one of them. covered: the vertices slid so far by this change (each
// slid once); false when op's are all among them.
bool TrackEditor::add_slide(MeshOp op, int du, int dv, std::set<std::array<int, 3>>& covered) {
    const auto mine = slid_vertices(op);
    bool fresh = false;
    for (const auto& [q, v] : mine) fresh |= covered.insert({op.placement, q, v}).second;
    if (!fresh || (du == 0 && dv == 0)) return false;
    for (auto it = edits_.ops.begin(); it != edits_.ops.end(); ++it) {
        if (it->kind != MeshOp::Slide || it->placement != op.placement) continue;
        const auto theirs = slid_vertices(*it);
        if (std::none_of(theirs.begin(), theirs.end(), [&](const auto& x) { return std::find(mine.begin(), mine.end(), x) != mine.end(); })) continue;
        it->points.resize(1);
        it->points[0][0] += du;
        it->points[0][1] += dv;
        if (it->points[0][0] == 0 && it->points[0][1] == 0) edits_.ops.erase(it);
        return true;
    }
    op.kind = MeshOp::Slide;
    op.points = {{du, dv, 0}};
    edits_.ops.push_back(op);
    return true;
}

bool TrackEditor::slide_texture(int du, int dv) {
    if (!pure_ || (du == 0 && dv == 0)) return false;
    std::vector<MeshOp> want;
    const auto add = [&](int pl, int part, int face, const std::array<int, 3>& spot) {
        MeshOp op;
        op.kind = MeshOp::Slide;
        op.placement = pl;
        op.part = part;
        op.face = face;
        op.at = spot;
        if (std::find(want.begin(), want.end(), op) == want.end()) want.push_back(op);
    };
    for (const FaceRef& f : faces_) {
        const Model& m = drawn_model(track_, size_t(f.placement));
        if (size_t(f.part) >= m.parts.size()) continue;
        const Part& part = m.parts[size_t(f.part)];
        for (size_t fi = 0; fi < part.faces.size(); ++fi)
            if (source_face({f.placement, f.part, int(fi)}) == f)
                for (size_t i = 0; i < part.faces[fi].count; ++i) add(f.placement, f.part, f.face, spot_of(part, part.vertices[part.faces[fi].vtx[i]]));
    }
    if (faces_.empty())
        for (const auto& item : selection_)
            for (const int c : item) add(corners_[size_t(c)].placement, -1, -1, corners_[size_t(c)].spot);
    if (want.empty()) return false;
    const State before = state();
    std::set<std::array<int, 3>> covered;
    for (const MeshOp& op : want) add_slide(op, du * kSlideSteps, dv * kSlideSteps, covered);
    remember(before);
    commit();
    return true;
}

bool TrackEditor::toggle_backs(std::string* why, bool* now_on) {
    const auto fail = [&](const char* w) {
        if (why) *why = w;
        return false;
    };
    if (!pure_) return fail("ONLY IN DEPTH PURE (P)");
    if (faces_.empty()) return fail("PICK A FACE OF THE TEXTURE FIRST (F)");
    const FaceRef& f = faces_.front();
    const Model& m = drawn_model(track_, size_t(f.placement));
    if (size_t(f.part) >= m.parts.size() || size_t(f.face) >= m.parts[size_t(f.part)].faces.size()) return fail("PICK A FACE OF THE TEXTURE FIRST (F)");
    const int material = m.parts[size_t(f.part)].faces[size_t(f.face)].material / 16;
    const State before = state();
    const auto it = std::find_if(edits_.ops.begin(), edits_.ops.end(), [&](const MeshOp& op) { return op.kind == MeshOp::Backs && op.material == material; });
    const bool on = it == edits_.ops.end();
    if (on) {
        MeshOp op;
        op.kind = MeshOp::Backs;
        op.placement = -1;
        op.material = material;
        edits_.ops.push_back(op);
    } else {
        edits_.ops.erase(it);
    }
    if (now_on) *now_on = on;
    remember(before);
    commit();
    return true;
}

// The outline round points in a plane (Andrew's convex hull), without the corners that sit
// within 2 units (or the share `bend` of the edge past them, up to 32 units) of the straight
// line between their neighbours: corners a hair off a line are not corners of the shape.
static std::vector<std::array<double, 2>> outline_round(std::vector<std::array<double, 2>> pts, double bend) {
    std::sort(pts.begin(), pts.end());
    pts.erase(std::unique(pts.begin(), pts.end(), [](const auto& a, const auto& b) { return std::fabs(a[0] - b[0]) < 0.5 && std::fabs(a[1] - b[1]) < 0.5; }), pts.end());
    const auto cross2 = [](const std::array<double, 2>& o, const std::array<double, 2>& a, const std::array<double, 2>& b) {
        return (a[0] - o[0]) * (b[1] - o[1]) - (a[1] - o[1]) * (b[0] - o[0]);
    };
    std::vector<std::array<double, 2>> hull;
    for (int pass = 0; pass < 2 && pts.size() >= 3; ++pass) {
        const size_t start = hull.size();
        for (size_t k = 0; k < pts.size(); ++k) {
            const auto& q = pts[pass == 0 ? k : pts.size() - 1 - k];
            while (hull.size() >= start + 2 && cross2(hull[hull.size() - 2], hull.back(), q) <= 0) hull.pop_back();
            hull.push_back(q);
        }
        hull.pop_back();
    }
    for (bool again = true; again && hull.size() > 3;) {
        again = false;
        for (size_t k = 0; k < hull.size() && hull.size() > 3; ++k) {
            const auto &a = hull[(k + hull.size() - 1) % hull.size()], &b = hull[(k + 1) % hull.size()];
            const double len = std::hypot(b[0] - a[0], b[1] - a[1]);
            if (cross2(a, hull[k], b) <= std::max(2.0, std::min(32.0, bend * len)) * len) {
                hull.erase(hull.begin() + std::ptrdiff_t(k));
                again = true;
            }
        }
    }
    return hull;
}

bool TrackEditor::even_wall(std::string* why, bool one) {
    const auto fail = [&](const char* w) {
        if (why) *why = w;
        return false;
    };
    if (!pure_) return fail("ONLY IN DEPTH PURE (P)");
    if (faces_.empty()) return fail("PICK THE WALL'S FACES FIRST (F, SHIFT+F)");
    // the picked faces as drawn: each corner (its vertex, the corner it is, its material)
    struct Corner {
        int placement, part, vertex, face, corner;
        uint16_t material;
        std::array<int, 3> spot;
    };
    std::vector<Corner> all;
    std::vector<D3> normals;
    for (const FaceRef& f : faces_) {
        const Model& m = drawn_model(track_, size_t(f.placement));
        if (size_t(f.part) >= m.parts.size()) continue;
        const Part& part = m.parts[size_t(f.part)];
        for (size_t fi = 0; fi < part.faces.size(); ++fi) {
            const Face& face = part.faces[fi];
            if (face.count < 3 || !(source_face({f.placement, f.part, int(fi)}) == f)) continue;
            D3 n{};
            std::vector<D3> at;
            for (size_t i = 0; i < face.count; ++i) {
                const auto it = index_.find({f.placement, spot_of(part, part.vertices[face.vtx[i]])});
                if (it == index_.end()) continue;
                const auto p = position(it->second);
                at.push_back({p[0], p[1], p[2]});
                all.push_back({f.placement, f.part, int(face.vtx[i]), f.face, it->second, face.material, it->first.spot});
            }
            for (size_t i = 0; i < at.size(); ++i) {  // (Newell's: the face's way)
                const D3 &a = at[i], &b = at[(i + 1) % at.size()];
                n[0] += (a[1] - b[1]) * (a[2] + b[2]);
                n[1] += (a[2] - b[2]) * (a[0] + b[0]);
                n[2] += (a[0] - b[0]) * (a[1] + b[1]);
            }
            if (dot3d(n, n) > 0) normals.push_back(unit3(n));
        }
    }
    if (normals.empty()) return fail("PICK THE WALL'S FACES FIRST (F, SHIFT+F)");
    D3 n{};
    for (const D3& q : normals) {
        const double c = dot3d(q, normals[0]);
        if (std::fabs(c) < 0.96) return fail("THE PICKED FACES DO NOT FACE THE SAME WAY");
        for (int k = 0; k < 3; ++k) n[size_t(k)] += c < 0 ? -q[size_t(k)] : q[size_t(k)];
    }
    n = unit3(n);
    // the plane through the corners' middle: each corner onto it, straight across
    std::set<int> corners;
    for (const Corner& c : all) corners.insert(c.corner);
    double mid = 0;
    for (const int c : corners) {
        const auto p = position(c);
        mid += dot3d(n, {p[0], p[1], p[2]}) / double(corners.size());
    }
    if (one)
        for (const Corner& c : all)
            if (c.material != all[0].material) return fail("THE PICKED FACES HAVE MORE THAN ONE TEXTURE");
    D3 across = cross3({0, 1, 0}, n);
    if (dot3d(across, across) < 1e-6) across = cross3({1, 0, 0}, n);
    across = unit3(across);
    const D3 down = cross3(n, across);
    // one: the outline, edges a little bent taken as straight (to 1%, up to 32 units), the corners
    // along them moved onto them, so that one face can cover them and the faces round still meet it
    std::vector<std::array<double, 2>> rough;
    if (one) {
        std::vector<std::array<double, 2>> pts;
        for (const int c : corners) {
            const auto p = position(c);
            pts.push_back({dot3d({p[0], p[1], p[2]}, across), dot3d({p[0], p[1], p[2]}, down)});
        }
        rough = outline_round(pts, 0.01);
    }
    const State before = state();
    for (const int c : corners) {
        const auto p = position(c);
        const double off = mid - dot3d(n, {p[0], p[1], p[2]});
        D3 move{n[0] * off, n[1] * off, n[2] * off};
        if (rough.size() >= 3) {
            const double s0 = dot3d({p[0], p[1], p[2]}, across), t0 = dot3d({p[0], p[1], p[2]}, down);
            double best = 1e30, ds = 0, dt = 0;
            for (size_t k = 0; k < rough.size(); ++k) {
                const auto &a = rough[k], &b = rough[(k + 1) % rough.size()];
                const double ex = b[0] - a[0], ey = b[1] - a[1], len2 = ex * ex + ey * ey;
                if (len2 < 1) continue;
                const double f = std::clamp(((s0 - a[0]) * ex + (t0 - a[1]) * ey) / len2, 0.0, 1.0);
                const double qs = a[0] + ex * f, qt = a[1] + ey * f, d = std::hypot(qs - s0, qt - t0);
                if (d < best && d <= std::max(2.0, std::min(32.0, 0.01 * std::sqrt(len2)))) best = d, ds = qs - s0, dt = qt - t0;
            }
            for (int k = 0; k < 3; ++k) move[size_t(k)] += across[size_t(k)] * ds + down[size_t(k)] * dt;
        }
        if (dot3d(move, move) < 1e-4) continue;
        const EditCorner& e = corners_[size_t(c)];
        edits_.corners[{e.placement, e.spot}] = {float(p[0] + move[0] - e.file[0]), float(p[1] + move[1] - e.file[1]), float(p[2] + move[2] - e.file[2])};
    }
    commit();  // (one: so that the faces round them meet the new face)
    // the texture: for each material one even mapping over the wall (across level, along down
    // it), fitted to the corners' texture spots as they are, each corner kept on its repeat
    std::map<uint16_t, std::vector<size_t>> by_material;
    for (size_t i = 0; i < all.size(); ++i) by_material[all[i].material].push_back(i);
    std::set<std::array<int, 3>> covered;
    for (const auto& [material, list] : by_material) {
        struct Sample {
            double s, t, uv[2];
            const Corner* c;
        };
        std::vector<Sample> samples;
        std::set<std::array<int, 3>> seen;
        for (const size_t i : list) {
            const Corner& c = all[i];
            if (!seen.insert({c.placement, c.part, c.vertex}).second) continue;
            const Model& m = drawn_model(track_, size_t(c.placement));
            const Part& part = m.parts[size_t(c.part)];
            const auto at = index_.find({c.placement, c.spot});  // (numbered anew by the commit)
            if (at == index_.end()) continue;
            const auto p = position(at->second);
            const double off = mid - dot3d(n, {p[0], p[1], p[2]});  // (on the plane)
            const D3 q{p[0] + n[0] * off, p[1] + n[1] * off, p[2] + n[2] * off};
            samples.push_back({dot3d(q, across), dot3d(q, down), {uv_at(part, size_t(c.vertex), 0), uv_at(part, size_t(c.vertex), 1)}, &c});
        }
        if (samples.size() < 3) continue;
        // (least squares: uv = a + b s + c t, the corners far off it left out, again)
        std::vector<char> use(samples.size(), 1);
        double fit[2][3]{};
        bool ok = false;
        for (int round = 0; round < 4; ++round) {
            for (int k = 0; k < 2; ++k) {
                double A[3][4]{};
                for (size_t i = 0; i < samples.size(); ++i) {
                    if (!use[i]) continue;
                    const Sample& x = samples[i];
                    double y = x.uv[k];
                    if (round > 0) y -= 256.0 * std::round((y - (fit[k][0] + fit[k][1] * x.s + fit[k][2] * x.t)) / 256.0);
                    const double r[3] = {1, x.s, x.t};
                    for (int a = 0; a < 3; ++a) {
                        for (int b = 0; b < 3; ++b) A[a][b] += r[a] * r[b];
                        A[a][3] += r[a] * y;
                    }
                }
                ok = true;
                for (int col = 0; col < 3 && ok; ++col) {  // (Gauss-Jordan)
                    int piv = col;
                    for (int r = col + 1; r < 3; ++r)
                        if (std::fabs(A[r][col]) > std::fabs(A[piv][col])) piv = r;
                    if (std::fabs(A[piv][col]) < 1e-9) ok = false;
                    else {
                        std::swap(A[piv], A[col]);
                        for (int r = 0; r < 3; ++r) {
                            if (r == col) continue;
                            const double f = A[r][col] / A[col][col];
                            for (int k2 = col; k2 < 4; ++k2) A[r][k2] -= f * A[col][k2];
                        }
                    }
                }
                if (!ok) break;
                for (int a = 0; a < 3; ++a) fit[k][a] = A[a][3] / A[a][a];
            }
            if (!ok) break;
            if (round >= 1)
                for (size_t i = 0; i < samples.size(); ++i)
                    for (int k = 0; k < 2; ++k) {
                        const Sample& x = samples[i];
                        const double f = fit[k][0] + fit[k][1] * x.s + fit[k][2] * x.t, d = x.uv[k] - f;
                        if (std::fabs(d - 256.0 * std::round(d / 256.0)) > 12.0) use[i] = 0;
                    }
        }
        if (!ok) continue;
        if (one) {
            // one face over them all: the outline round their corners (they must fill it), on the
            // plane, the texture as fitted; the faces put away
            std::vector<std::array<double, 2>> pts;
            for (const Sample& x : samples) pts.push_back({x.s, x.t});
            const auto hull = outline_round(pts, 0.0);
            const auto cross2 = [](const std::array<double, 2>& o, const std::array<double, 2>& a, const std::array<double, 2>& b) {
                return (a[0] - o[0]) * (b[1] - o[1]) - (a[1] - o[1]) * (b[0] - o[0]);
            };
            if (hull.size() < 3) return fail("THOSE FACES MAKE NO SHAPE");
            if (hull.size() > 64) return fail("TOO MANY CORNERS ROUND THEM");
            double hull_area = 0, faces_area = 0;
            for (size_t k = 0; k < hull.size(); ++k) hull_area += cross2({0, 0}, hull[k], hull[(k + 1) % hull.size()]) / 2;
            for (const FaceRef& f : faces_) {
                const Model& m = drawn_model(track_, size_t(f.placement));
                const Part& part = m.parts[size_t(f.part)];
                for (size_t fi = 0; fi < part.faces.size(); ++fi) {
                    const Face& face = part.faces[fi];
                    if (face.count < 3 || !(source_face({f.placement, f.part, int(fi)}) == f)) continue;
                    std::vector<std::array<double, 2>> poly;
                    for (size_t i = 0; i < face.count; ++i) {
                        const auto it = index_.find({f.placement, spot_of(part, part.vertices[face.vtx[i]])});
                        if (it == index_.end()) continue;
                        const auto p = position(it->second);
                        poly.push_back({dot3d({p[0], p[1], p[2]}, across), dot3d({p[0], p[1], p[2]}, down)});
                    }
                    double a = 0;
                    for (size_t k = 0; k < poly.size(); ++k) a += cross2({0, 0}, poly[k], poly[(k + 1) % poly.size()]) / 2;
                    faces_area += std::fabs(a);
                }
            }
            if (std::fabs(hull_area) > faces_area * 1.02 + 2000.0) return fail("THEY DO NOT FILL ONE SHAPE WITHOUT HOLES OR NOTCHES");
            MeshOp op;
            op.kind = MeshOp::Flat;
            op.placement = -1;
            op.material = all[0].material / 16;
            for (const auto& h : hull) {
                const D3 w{across[0] * h[0] + down[0] * h[1] + n[0] * mid, across[1] * h[0] + down[1] * h[1] + n[1] * mid, across[2] * h[0] + down[2] * h[1] + n[2] * mid};
                op.points.push_back({int(std::lround(w[0])), int(std::lround(w[1])), int(std::lround(w[2]))});
                std::array<int, 2> uv{};
                for (int k = 0; k < 2; ++k) uv[size_t(k)] = int(std::lround((fit[k][0] + fit[k][1] * h[0] + fit[k][2] * h[1]) * kSlideSteps));
                op.uvs.push_back(uv);
            }
            Placement fp;
            Model fm;
            if (!scr::make_flat(track_, op, fp, fm)) return fail("THOSE FACES MAKE NO SHAPE");
            for (const FaceRef& f : std::vector<FaceRef>(faces_)) mesh_op({MeshOp::Hide, f.placement, f.part, f.face, {}}, nullptr);
            edits_.ops.push_back(op);
            remember(before);
            clear_selection();
            commit();
            select_pieces({int(track_.placements.size()) - 1});
            return true;
        }
        for (size_t i = 0; i < samples.size(); ++i) {
            if (!use[i]) continue;
            const Sample& x = samples[i];
            int d[2];
            for (int k = 0; k < 2; ++k) {
                const double f = fit[k][0] + fit[k][1] * x.s + fit[k][2] * x.t;
                const double target = f + 256.0 * std::round((x.uv[k] - f) / 256.0);
                d[k] = int(std::lround((target - x.uv[k]) * kSlideSteps));
            }
            MeshOp op;
            op.placement = x.c->placement;
            op.part = x.c->part;
            op.face = x.c->face;
            op.at = x.c->spot;
            add_slide(op, d[0], d[1], covered);
        }
    }
    remember(before);
    commit();
    return true;
}

bool TrackEditor::copy_pieces(float dx, float dy, float dz) {
    const std::set<int> pieces = picked_pieces();
    if (!pure_ || pieces.empty()) return false;
    const State before = state();
    std::set<int> made;
    for (const int p : pieces) {
        const int at = int(track_.placements.size() + made.size());
        made.insert(at);
        edits_.ops.push_back({MeshOp::Copy, p, 0, 0, {int(std::lround(dx)), int(std::lround(dy)), int(std::lround(dz))}});
        // with its edits so far
        for (const MeshOp& op : before.ops)  // (Tile among them)
            if (op.kind != MeshOp::Copy && op.placement == p) {
                MeshOp o = op;
                o.placement = at;
                edits_.ops.push_back(o);
            }
        for (const auto& [k, d] : before.corners)
            if (k.placement == p) edits_.corners[{at, k.spot}] = d;
    }
    remember(before);
    clear_selection();
    commit();
    select_pieces(made);
    return true;
}

bool TrackEditor::copy_along(const std::array<float, 3>& a, int sign) {
    const std::set<int> pieces = picked_pieces();
    if (!pure_ || pieces.empty()) return false;
    // how far they reach along the axis: their corners where they are now
    float lo = 0, hi = 0;
    bool any = false;
    for (size_t i = 0; i < corners_.size(); ++i) {
        if (!pieces.count(corners_[i].placement)) continue;
        const auto p = position(int(i));
        const float t = p[0] * a[0] + p[1] * a[1] + p[2] * a[2];
        lo = any ? std::min(lo, t) : t;
        hi = any ? std::max(hi, t) : t;
        any = true;
    }
    const float len = (hi - lo) * (sign < 0 ? -1.0f : 1.0f);
    if (!any || std::abs(len) < 1.0f) return false;
    return copy_pieces(a[0] * len, a[1] * len, a[2] * len);
}

// (the new corners start where the moved surface has them)
void TrackEditor::move_born(const FaceRef& f, const Born& born) {
    Model m = base_model(track_, size_t(f.placement));
    for (const MeshOp& op : edits_.ops)
        if (op.kind != MeshOp::Copy && op.placement == f.placement) {
            Born ignored;
            apply_op(m, op, ignored);
        }
    const Part& part = m.parts[size_t(f.part)];
    for (const auto& [v, from] : born) {
        const CornerKey key{f.placement, spot_of(part, part.vertices[v])};
        if (edits_.corners.count(key)) continue;
        std::array<float, 3> d{};
        for (const auto& [k, w] : from) {
            const CornerKey kk{f.placement, spot_of(part, part.vertices[k])};
            std::array<float, 3> e{};
            if (const auto it = edits_.corners.find(kk); it != edits_.corners.end()) {
                e = it->second;
            } else if (const auto at = index_.find(kk); at != index_.end()) {
                const auto &a = auto_pos_[size_t(at->second)], &b = corners_[size_t(at->second)].file;
                e = {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
            }
            for (size_t i = 0; i < 3; ++i) d[i] += e[i] * w;
        }
        if (d != std::array<float, 3>{}) edits_.corners[key] = d;
    }
}

bool TrackEditor::mesh_op(const MeshOp& op, std::vector<FaceRef>* made) {
    if (!pure_ || op.placement < 0 || size_t(op.placement) >= track_.placements.size()) return false;
    Model m = base_model(track_, size_t(op.placement));
    Born born;
    for (const MeshOp& o : edits_.ops)
        if (o.kind != MeshOp::Copy && o.placement == op.placement) {
            Born ignored;
            apply_op(m, o, ignored);
        }
    std::vector<int> faces;
    if (!apply_op(m, op, born, &faces)) return false;
    edits_.ops.push_back(op);
    move_born({op.placement, op.part, op.face}, born);
    if (made)
        for (const int f : faces) made->push_back({op.placement, op.part, f});
    return true;
}

namespace {
bool textured(const Material& m) { return m.width > 0 && m.height > 0 && m.type != 8 && m.type != 9; }
} // namespace

bool TrackEditor::make_flat(std::string* why) {
    const auto fail = [&](const char* what) {
        if (why) *why = what;
        return false;
    };
    if (!pure_) return fail("ONLY IN DEPTH PURE (P)");
    std::vector<int> picked;
    for (const auto& item : selection_)
        for (const int c : item)
            if (std::find(picked.begin(), picked.end(), c) == picked.end()) picked.push_back(c);
    MeshOp op;
    op.kind = MeshOp::Flat;
    op.placement = -1;
    for (const int c : picked) {
        const auto w = position(c);
        op.points.push_back({int(std::lround(w[0])), int(std::lround(w[1])), int(std::lround(w[2]))});
    }
    if (op.points.size() > 64) return fail("TOO MANY CORNERS (64 AT MOST)");
    // the texture of a face of the first corner, else the first texture there is
    op.material = -1;
    const auto* lib = track_.materials ? &*track_.materials : nullptr;
    if (!picked.empty()) {
        const Model& m = drawn_model(track_, size_t(corners_[size_t(picked[0])].placement));
        for (const auto& [part, face] : faces_of(picked[0])) {
            const Face& f = m.parts[size_t(part)].faces[size_t(face)];
            const Material* mat = lib ? lib->find(f.material) : nullptr;
            if (mat && textured(*mat)) {
                op.material = f.material / 16;
                break;
            }
        }
    }
    for (size_t i = 0; op.material < 0 && lib && i < lib->materials().size(); ++i)
        if (textured(lib->materials()[i])) op.material = int(i);
    if (op.material < 0) op.material = 0;
    Placement p;
    Model m;
    if (!scr::make_flat(track_, op, p, m)) return fail(picked.size() < 3 ? "PICK THREE CORNERS OR MORE" : "THOSE CORNERS MAKE NO FLAT (IN A LINE?)");
    const State before = state();
    edits_.ops.push_back(op);
    remember(before);
    clear_selection();
    commit();
    select_pieces({int(track_.placements.size()) - 1});
    return true;
}

std::vector<int> TrackEditor::flat_ops() const {
    std::vector<int> out(own_placements(track_), -1);
    for (size_t i = 0; i < edits_.ops.size(); ++i) {
        const MeshOp& op = edits_.ops[i];
        if (op.kind == MeshOp::Flat) out.push_back(int(i));
        else if (op.kind == MeshOp::Copy) out.push_back(size_t(op.placement) < out.size() ? out[size_t(op.placement)] : -1);
    }
    return out;
}

std::vector<const MeshOp*> TrackEditor::picked_flats() const {
    const std::vector<int> of = flat_ops();
    std::vector<const MeshOp*> out;
    for (const int p : picked_pieces())
        if (size_t(p) < of.size() && of[size_t(p)] >= 0) {
            const MeshOp* op = &edits_.ops[size_t(of[size_t(p)])];
            if (std::find(out.begin(), out.end(), op) == out.end()) out.push_back(op);
        }
    return out;
}

bool TrackEditor::change_flats(const std::function<bool(MeshOp&)>& change) {
    const std::vector<int> of = flat_ops();
    std::set<int> ops;
    for (const int p : picked_pieces())
        if (size_t(p) < of.size() && of[size_t(p)] >= 0) ops.insert(of[size_t(p)]);
    if (ops.empty()) return false;
    const State before = state();
    bool any = false;
    for (const int i : ops) any = change(edits_.ops[size_t(i)]) || any;
    if (!any) return false;
    remember(before);
    commit();
    return true;
}

bool TrackEditor::flat_texture(int step) {
    const auto* lib = track_.materials ? &*track_.materials : nullptr;
    if (!lib) return false;
    std::vector<int> list;
    for (size_t i = 0; i < lib->materials().size(); ++i)
        if (textured(lib->materials()[i])) list.push_back(int(i));
    if (list.empty()) return false;
    return change_flats([&](MeshOp& op) {
        const auto at = std::lower_bound(list.begin(), list.end(), op.material);
        const long n = long(list.size());
        long i = long(at - list.begin());
        if (at == list.end() || *at != op.material) i = step > 0 ? i - 1 : i;  // (not in the list: the nearest)
        i = ((i + step) % n + n) % n;
        if (list[size_t(i)] == op.material) return false;
        op.material = list[size_t(i)];
        return true;
    });
}

bool TrackEditor::flat_texture_of(const FaceRef& f) {
    if (f.placement < 0) return false;
    const Model& m = drawn_model(track_, size_t(f.placement));
    if (size_t(f.part) >= m.parts.size() || size_t(f.face) >= m.parts[size_t(f.part)].faces.size()) return false;
    const int material = m.parts[size_t(f.part)].faces[size_t(f.face)].material / 16;
    return change_flats([&](MeshOp& op) {
        if (op.material == material) return false;
        op.material = material;
        return true;
    });
}

bool TrackEditor::flat_tiles(int across, int along) {
    return change_flats([&](MeshOp& op) {
        const std::array<int, 2> now{std::clamp(op.tiles[0] + across, 1, 100), std::clamp(op.tiles[1] + along, 1, 100)};
        op.uvs.clear();  // (laid anew)
        if (now == op.tiles) return false;
        op.tiles = now;
        return true;
    });
}

bool TrackEditor::flat_turn() {
    return change_flats([](MeshOp& op) {
        op.quarters = (op.quarters + 1) & 3;
        op.uvs.clear();
        return true;
    });
}

bool TrackEditor::split_faces() {
    const State before = state();
    std::vector<FaceRef> made;
    for (const FaceRef& f : faces_) mesh_op({MeshOp::Split, f.placement, f.part, f.face, {}}, &made);
    if (made.empty()) return false;
    remember(before);
    commit();
    clear_selection();
    for (const FaceRef& f : made) select_face(f, true);
    return true;
}

bool TrackEditor::add_point(const FaceRef& f, const Camera& cam, const Framebuffer& fb, float mx, float my) {
    if (!pure_ || f.placement < 0) return false;
    // where the line of sight meets the (moved) face: the weights there put it on the face as the file has it
    const Model& m = drawn_model(track_, size_t(f.placement));
    const Part& part = m.parts[size_t(f.part)];
    const Mat3 view = view_matrix(cam);
    const float scale = float(fb.height()) / 200.0f;
    const float px = (float(fb.width()) * 0.5f - mx) / (cam.focal * fb.unit_x()), py = (cam.center_y * scale - my) / (cam.focal * scale);
    const auto dir = turn_back(view, px, py, -1.0f), from = turn_back(view, 0, 0, 128.0f);
    float best = -1e9f;
    std::array<int, 3> at{};
    for (size_t fi = 0; fi < part.faces.size(); ++fi) {
        if (source_face({f.placement, f.part, int(fi)}).face != f.face) continue;
        const Face& face = part.faces[fi];
        for (size_t k = 1; k + 1 < face.count; ++k) {
            const uint16_t idx[3] = {face.vtx[0], face.vtx[k], face.vtx[k + 1]};
            std::array<float, 3> w[3];
            bool known = true;
            for (int i = 0; i < 3; ++i) {
                const auto it = index_.find({f.placement, spot_of(part, part.vertices[idx[i]])});
                if (it == index_.end()) known = false;
                else w[i] = position(it->second);
            }
            if (!known) continue;
            const std::array<float, 3> u{w[1][0] - w[0][0], w[1][1] - w[0][1], w[1][2] - w[0][2]}, v{w[2][0] - w[0][0], w[2][1] - w[0][1], w[2][2] - w[0][2]};
            const std::array<float, 3> x{u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]};
            const std::array<float, 3> e{w[0][0] - cam.x, w[0][1] - cam.y, w[0][2] - cam.z};
            const float den = dir[0] * x[0] + dir[1] * x[1] + dir[2] * x[2];
            if (std::fabs(den) < 1e-9f) continue;
            const float d = ((e[0] - from[0]) * x[0] + (e[1] - from[1]) * x[1] + (e[2] - from[2]) * x[2]) / den;
            const std::array<float, 3> r{from[0] + dir[0] * d - e[0], from[1] + dir[1] * d - e[1], from[2] + dir[2] * d - e[2]};
            const float uu = u[0] * u[0] + u[1] * u[1] + u[2] * u[2], vv = v[0] * v[0] + v[1] * v[1] + v[2] * v[2],
                        uv = u[0] * v[0] + u[1] * v[1] + u[2] * v[2], ru = r[0] * u[0] + r[1] * u[1] + r[2] * u[2],
                        rv = r[0] * v[0] + r[1] * v[1] + r[2] * v[2], det = uu * vv - uv * uv;
            if (det <= 0) continue;
            const float s = (ru * vv - rv * uv) / det, t = (rv * uu - ru * uv) / det, least = std::min({s, t, 1 - s - t});
            if (least <= best) continue;
            best = least;
            const auto mix = [&](float a, float b, float c) { return int(std::lround(a * (1 - s - t) + b * s + c * t)); };
            const Vec3i16 &a = part.vertices[idx[0]], &b = part.vertices[idx[1]], &c = part.vertices[idx[2]];
            at = {mix(a.x, b.x, c.x) + part.offset[0], mix(a.y, b.y, c.y) + part.offset[1], mix(a.z, b.z, c.z) + part.offset[2]};
        }
    }
    if (best < -0.2f) return false;
    const State before = state();
    const size_t known = corners_.size();
    std::set<CornerKey> had;
    for (const EditCorner& c : corners_)
        if (c.placement == f.placement) had.insert({c.placement, c.spot});
    if (!mesh_op({MeshOp::Point, f.placement, f.part, f.face, at}, nullptr)) return false;
    (void)known;
    remember(before);
    commit();
    clear_selection();
    for (size_t i = 0; i < corners_.size(); ++i)
        if (corners_[i].placement == f.placement && !had.count({f.placement, corners_[i].spot})) selection_.push_back({int(i)});
    return true;
}

bool TrackEditor::hide_faces() {
    const State before = state();
    bool any = false;
    for (const FaceRef& f : faces_) any |= mesh_op({MeshOp::Hide, f.placement, f.part, f.face, {}}, nullptr);
    if (!any) return false;
    remember(before);
    clear_selection();
    commit();
    return true;
}

bool TrackEditor::selected_middle(std::array<float, 3>& middle) const {
    middle = {};
    int n = 0;
    for (const auto& item : selection_)
        for (const int c : item) {
            const auto p = position(c);
            for (size_t k = 0; k < 3; ++k) middle[k] += p[k];
            ++n;
        }
    for (float& v : middle) v /= float(std::max(n, 1));
    return n > 0;
}

void TrackEditor::begin_drag() {
    if (selection_.empty()) return;
    dragging_ = true;
    drag_from_ = state();
    drag_pos_.clear();
    std::set<int> done;
    for (const auto& item : selection_)
        for (const int c : item)
            if (done.insert(c).second) drag_pos_.push_back({c, position(c)});
}

void TrackEditor::drag(float dx, float dy, float dz) {
    if (!dragging_) return;
    for (const auto& [c, p] : drag_pos_) set_position(c, {p[0] + dx, p[1] + dy, p[2] + dz});
    apply_track_edits(track_, base_, edits_, pure_);
}

void TrackEditor::end_drag() {
    if (!dragging_) return;
    dragging_ = false;
    if (state() == drag_from_) return;
    remember(drag_from_);
    commit();
}

void TrackEditor::remember(State before) {
    undo_.push_back(std::move(before));
    redo_.clear();
}

void TrackEditor::restore(const State& s) {
    edits_.corners = s.corners;
    if (edits_.ops != s.ops) faces_.clear();
    edits_.ops = s.ops;
    commit();
}

void TrackEditor::select(std::vector<int> item, bool add) {
    faces_.clear();
    if (!add) {
        selection_ = {std::move(item)};
        return;
    }
    std::vector<int> sorted = item;
    std::sort(sorted.begin(), sorted.end());
    for (auto it = selection_.begin(); it != selection_.end(); ++it) {
        std::vector<int> s = *it;
        std::sort(s.begin(), s.end());
        if (s == sorted) {
            selection_.erase(it);
            return;
        }
    }
    selection_.push_back(std::move(item));
}

void TrackEditor::set_position(int corner, const std::array<float, 3>& world) {
    const EditCorner& c = corners_[size_t(corner)];
    edits_.corners[{c.placement, c.spot}] = {world[0] - c.file[0], world[1] - c.file[1], world[2] - c.file[2]};
}

bool TrackEditor::snap(bool onto_first) {
    if (selection_.size() < 2) return false;
    const State before = state();
    std::vector<std::pair<int, int>> pairs;  // (stays or meets, moves or meets)
    if (selection_.size() == 2 && selection_[0].size() == selection_[1].size() && selection_[0].size() <= 2) {
        const auto& a = selection_[0];
        const auto& b = selection_[1];
        if (a.size() == 1) {
            pairs = {{a[0], b[0]}};
        } else {
            // each end of the first edge with the nearer end of the second
            const float straight = dist2(position(a[0]), position(b[0])) + dist2(position(a[1]), position(b[1]));
            const float crossed = dist2(position(a[0]), position(b[1])) + dist2(position(a[1]), position(b[0]));
            pairs = straight <= crossed ? std::vector<std::pair<int, int>>{{a[0], b[0]}, {a[1], b[1]}}
                                        : std::vector<std::pair<int, int>>{{a[0], b[1]}, {a[1], b[0]}};
        }
        for (const auto& [x, y] : pairs) {
            if (x == y) continue;
            const auto px = position(x), py = position(y);
            if (onto_first) {
                set_position(y, px);
            } else {
                const std::array<float, 3> mid{(px[0] + py[0]) * 0.5f, (px[1] + py[1]) * 0.5f, (px[2] + py[2]) * 0.5f};
                set_position(x, mid);
                set_position(y, mid);
            }
        }
    } else {
        std::vector<int> all;
        for (const auto& item : selection_)
            for (const int c : item)
                if (std::find(all.begin(), all.end(), c) == all.end()) all.push_back(c);
        std::array<float, 3> target = position(all[0]);
        if (!onto_first) {
            target = {0, 0, 0};
            for (const int c : all) {
                const auto p = position(c);
                for (int k = 0; k < 3; ++k) target[size_t(k)] += p[size_t(k)];
            }
            for (float& v : target) v /= float(all.size());
        }
        for (const int c : all) set_position(c, target);
    }
    if (state() == before) return false;
    remember(before);
    commit();
    return true;
}

std::array<float, 3> TrackEditor::ball_at(const Camera& cam, const Framebuffer& fb, const Renderer* depth, float mx, float my, int hover_corner, float& reach) const {
    if (hover_corner >= 0 && size_t(hover_corner) < corners_.size()) return position(hover_corner);
    if (const float iz = depth ? depth->depth_at(int(mx), int(my)) : 0.0f; iz > 0) reach = 1.0f / iz;
    // (the projection backwards: d = 128 - z from the eye, see ScreenProjection)
    const float scale = float(fb.height()) / 200.0f;
    const float x = (float(fb.width()) * 0.5f - mx) / (cam.focal * fb.unit_x()) * reach, y = (cam.center_y * scale - my) / (cam.focal * scale) * reach, z = 128.0f - reach;
    const Mat3 v = view_matrix(cam);
    return {cam.x + v.m[0][0] * x + v.m[1][0] * y + v.m[2][0] * z, cam.y + v.m[0][1] * x + v.m[1][1] * y + v.m[2][1] * z,
            cam.z + v.m[0][2] * x + v.m[1][2] * y + v.m[2][2] * z};
}

std::vector<int> TrackEditor::corners_in(const std::array<float, 3>& middle, float radius) const {
    std::vector<int> out;
    for (size_t i = 0; i < corners_.size(); ++i)
        if (!(road_locked_ && corners_[i].road) && dist2(position(int(i)), middle) <= radius * radius) out.push_back(int(i));
    return out;
}

bool TrackEditor::meet_in(const std::array<float, 3>& middle, float radius) {
    const std::vector<int> in = corners_in(middle, radius);
    std::vector<std::array<float, 3>> spots;
    for (const int c : in) {
        const auto p = position(c);
        if (std::none_of(spots.begin(), spots.end(), [&](const auto& s) { return dist2(s, p) < 0.01f; })) spots.push_back(p);
    }
    if (spots.size() < 2) return false;
    std::array<float, 3> to{};
    for (const auto& s : spots)
        for (size_t k = 0; k < 3; ++k) to[k] += s[k] / float(spots.size());
    const State before = state();
    for (const int c : in) set_position(c, to);
    remember(before);
    // (picked, by what they are: the corners may be numbered anew)
    selection_.clear();
    faces_.clear();
    for (const int c : in) selection_.push_back({c});
    commit();
    return true;
}

void TrackEditor::draw_ball(const Camera& cam, Framebuffer& fb, const std::array<float, 3>& middle, float radius, const Colors& colors) const {
    const ScreenProjection project(cam, fb);
    const int r = std::max(1, fb.height() / 540);
    const auto dot = [&](const std::array<float, 3>& p, int size, uint8_t c) {
        float x, y, iz;
        if (!project(p[0], p[1], p[2], x, y, iz)) return;
        for (int v = -size; v <= size; ++v)
            for (int u = -size; u <= size; ++u) {
                const int px = int(std::lround(x)) + u, py = int(std::lround(y)) + v;
                if (px >= 0 && py >= 0 && px < fb.width() && py < fb.height()) fb.at(px, py) = c;
            }
    };
    // three rings round the axes
    for (int pass = 0; pass < 2; ++pass)
        for (int ring = 0; ring < 3; ++ring)
            for (int i = 0; i < 720; ++i) {
                const float a = float(i) * 6.2831853f / 720.0f;
                std::array<float, 3> p = middle;
                p[size_t(ring)] += std::cos(a) * radius;
                p[size_t((ring + 1) % 3)] += std::sin(a) * radius;
                dot(p, pass ? r - 1 : r, pass ? colors.hover : colors.shadow);
            }
    dot(middle, r, colors.hover);
    for (const int c : corners_in(middle, radius)) dot(position(c), 3 * r, colors.selected);
}

bool TrackEditor::nudge(float dx, float dy, float dz) {
    if (selection_.empty()) return false;
    const State before = state();
    std::set<int> done;
    for (const auto& item : selection_)
        for (const int c : item)
            if (done.insert(c).second) {
                const auto p = position(c);
                set_position(c, {p[0] + dx, p[1] + dy, p[2] + dz});
            }
    remember(before);
    commit();
    return true;
}

bool TrackEditor::line_up() {
    std::vector<int> picked;
    for (const auto& item : selection_)
        for (const int c : item)
            if (std::find(picked.begin(), picked.end(), c) == picked.end()) picked.push_back(c);
    if (picked.size() < 3) return false;
    const auto a = position(picked.front()), b = position(picked.back());
    const std::array<float, 3> d{b[0] - a[0], b[1] - a[1], b[2] - a[2]};
    const float dd = d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
    if (!(dd > 1.0f)) return false;
    const State before = state();
    for (size_t i = 1; i + 1 < picked.size(); ++i) {
        const auto p = position(picked[i]);
        // (the nearest point of the line: each slides square onto it)
        const float t = ((p[0] - a[0]) * d[0] + (p[1] - a[1]) * d[1] + (p[2] - a[2]) * d[2]) / dd;
        set_position(picked[i], {a[0] + d[0] * t, a[1] + d[1] * t, a[2] + d[2] * t});
    }
    if (state() == before) return false;
    remember(before);
    commit();
    return true;
}

bool TrackEditor::rotate(const std::array<float, 3>& axis, float degrees) {
    std::array<float, 3> mid{};
    const float len = std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
    if (!(len > 0) || !selected_middle(mid)) return false;
    std::array<int, 3> by{};
    for (size_t k = 0; k < 3; ++k) by[k] = int(std::lround(double(axis[k]) / len * degrees * 1000.0));
    if (by == std::array<int, 3>{}) return false;
    const State before = state();
    const Mat3 m = turn_matrix(by);
    std::set<int> done;
    for (const auto& item : selection_)
        for (const int c : item)
            if (done.insert(c).second) {
                const auto p = position(c);
                const auto q = turn(m, p[0] - mid[0], p[1] - mid[1], p[2] - mid[2]);
                set_position(c, {mid[0] + q[0], mid[1] + q[1], mid[2] + q[2]});
            }
    if (pure_) {
        // the pieces picked whole
        std::map<int, size_t> of, all;
        for (const int c : done) ++of[corners_[size_t(c)].placement];
        for (const EditCorner& c : corners_) ++all[c.placement];
        for (const auto& [p, n] : of) {
            if (all[p] != n) continue;
            // (turned on about the same axis: one line)
            MeshOp* last = nullptr;
            for (MeshOp& op : edits_.ops)
                if (op.kind == MeshOp::Turn && op.placement == p) last = &op;
            if (last) {
                const double a[3] = {double(last->at[0]), double(last->at[1]), double(last->at[2])}, b[3] = {double(by[0]), double(by[1]), double(by[2])};
                const double cx = a[1] * b[2] - a[2] * b[1], cy = a[2] * b[0] - a[0] * b[2], cz = a[0] * b[1] - a[1] * b[0];
                if (cx == 0 && cy == 0 && cz == 0) {
                    for (size_t k = 0; k < 3; ++k) last->at[k] += by[k];
                    continue;
                }
            }
            edits_.ops.push_back({MeshOp::Turn, p, 0, 0, by});
        }
    }
    remember(before);
    commit();
    return true;
}

bool TrackEditor::scale(const std::array<float, 3>* axis, float factor) {
    std::array<float, 3> mid{};
    if (!(factor > 0) || factor == 1.0f || !selected_middle(mid)) return false;
    const State before = state();
    std::set<int> done;
    for (const auto& item : selection_)
        for (const int c : item)
            if (done.insert(c).second) {
                auto p = position(c);
                const std::array<float, 3> d{p[0] - mid[0], p[1] - mid[1], p[2] - mid[2]};
                const float along = axis ? d[0] * (*axis)[0] + d[1] * (*axis)[1] + d[2] * (*axis)[2] : 0.0f;
                for (size_t k = 0; k < 3; ++k) p[k] += (axis ? (*axis)[k] * along : d[k]) * (factor - 1.0f);
                set_position(c, p);
            }
    remember(before);
    commit();
    return true;
}

std::array<float, 3> TrackEditor::axis(int which, bool own) const {
    std::array<float, 3> a{};
    a[size_t(which)] = 1;
    if (!own || selection_.empty() || selection_[0].empty()) return a;
    const int p = corners_[size_t(selection_[0][0])].placement;
    a = turn(rot_[size_t(p)], a[0], a[1], a[2]);
    for (const MeshOp& op : edits_.ops)
        if (op.kind == MeshOp::Turn && op.placement == p) a = turn(turn_matrix(op.at), a[0], a[1], a[2]);
    return a;
}

void TrackEditor::draw_axis(const Camera& cam, Framebuffer& fb, const std::array<float, 3>& axis, uint8_t color, uint8_t shadow, bool bold) const {
    std::array<float, 3> mid{};
    if (!selected_middle(mid)) return;
    // (as long as it looks: a fifth of the way to the eye)
    const float dx = mid[0] - cam.x, dy = mid[1] - cam.y, dz = mid[2] - cam.z;
    const float len = std::max(100.0f, std::sqrt(dx * dx + dy * dy + dz * dz) * 0.4f);
    const ScreenProjection project(cam, fb);
    const int r = std::max(1, fb.height() / 540) * (bold ? 2 : 1);
    for (int pass = 0; pass < 2; ++pass)
        for (int i = -500; i <= 500; ++i) {
            const float t = len * float(i) / 500.0f;
            float x, y, z;
            if (!project(mid[0] + axis[0] * t, mid[1] + axis[1] * t, mid[2] + axis[2] * t, x, y, z)) continue;
            const int q = r + 1 - pass;
            for (int v = -q; v <= q; ++v)
                for (int u = -q; u <= q; ++u) {
                    const int px = int(std::lround(x)) + u, py = int(std::lround(y)) + v;
                    if (px >= 0 && py >= 0 && px < fb.width() && py < fb.height()) fb.at(px, py) = pass ? color : shadow;
                }
        }
}

float TrackEditor::drag_along(const Camera& cam, const std::array<float, 3>& from, const std::array<float, 3>& axis, float right, float up) {
    const Mat3 vm = view_matrix(cam);
    const std::array<float, 3> eye{from[0] - cam.x, from[1] - cam.y, from[2] - cam.z};
    const auto row = [&](int i, const std::array<float, 3>& v) { return vm.m[i][0] * v[0] + vm.m[i][1] * v[1] + vm.m[i][2] * v[2]; };
    const float depth = std::max(128.0f - row(2, eye), 200.0f), away = -row(2, axis);
    // how the axis runs across the screen there, per unit
    const float px = row(0, axis) - away * row(0, eye) / depth, py = row(1, axis) - away * row(1, eye) / depth;
    // (an axis pointing nearly at the eye: slower, not wild)
    const float t = (right * px + up * py) / std::max(px * px + py * py, 0.01f);
    // it looks smaller the farther it goes (and never reaches the vanishing point)
    return t / std::max(1.0f - t * away / depth, 0.1f);
}

float TrackEditor::nudge_way(const std::array<float, 3>& axis, const std::array<float, 3>& key, const std::array<float, 3>& ahead,
                             const std::array<float, 3>& right) {
    const auto dot = [&](const std::array<float, 3>& v) { return axis[0] * v[0] + axis[1] * v[1] + axis[2] * v[2]; };
    const float along = dot(key);
    if (std::abs(along) > 0.2f) return along > 0 ? 1.0f : -1.0f;
    float best = axis[1];
    for (const float d : {dot(ahead), dot(right)})
        if (std::abs(d) > std::abs(best)) best = d;
    // (up, right and page up go one way, their opposites the other)
    const auto key_dot = [&](const std::array<float, 3>& v) { return key[0] * v[0] + key[1] * v[1] + key[2] * v[2]; };
    const bool back = key_dot(ahead) + key_dot(right) + key[1] < 0;
    return (best > 0) != back ? 1.0f : -1.0f;
}

bool TrackEditor::reset_selected() {
    const State before = state();
    for (const auto& item : selection_)
        for (const int c : item) edits_.corners.erase({corners_[size_t(c)].placement, corners_[size_t(c)].spot});
    if (pure_) {
        // (a whole piece put back is not turned either)
        std::set<int> left;
        for (const auto& kv : edits_.corners) left.insert(kv.first.placement);
        const std::set<int> pieces = picked_pieces();
        std::erase_if(edits_.ops, [&](const MeshOp& op) { return op.kind == MeshOp::Turn && pieces.count(op.placement) && !left.count(op.placement); });
    }
    if (state() == before) return false;
    remember(before);
    commit();
    return true;
}

bool TrackEditor::undo() {
    if (undo_.empty()) return false;
    redo_.push_back(state());
    const State s = undo_.back();
    undo_.pop_back();
    restore(s);
    return true;
}

bool TrackEditor::redo() {
    if (redo_.empty()) return false;
    undo_.push_back(state());
    const State s = redo_.back();
    redo_.pop_back();
    restore(s);
    return true;
}

void TrackEditor::commit() {
    apply_track_edits(track_, base_, edits_, pure_);
    if (pure_) rebuild();
    find_gaps();
    dirty_ = true;
}

void TrackEditor::find_gaps() {
    gaps_.clear();
    // the corners where road pieces meet (the welding's: road pieces, and scenery with painted lines)
    std::vector<int> joint;
    for (size_t i = 0; i < corners_.size(); ++i) {
        const EditCorner& c = corners_[i];
        const Placement& p = track_.placements[size_t(c.placement)];
        if (!c.open || p.object < 0 || size_t(p.object) >= track_.objects.size()) continue;
        if (p.slot != 0 && !base_model(track_, size_t(c.placement)).has_strips) continue;
        joint.push_back(int(i));
    }
    constexpr float kFar = 200.0f;
    std::vector<std::array<float, 3>> pos(joint.size());
    std::unordered_map<int64_t, std::vector<int>> grid;
    auto cell = [&](float v) { return int64_t(std::floor(v / kFar)); };
    auto key = [](int64_t gx, int64_t gz) { return (gx << 32) ^ (gz & 0xffffffff); };
    for (size_t i = 0; i < joint.size(); ++i) {
        pos[i] = position(joint[i]);
        grid[key(cell(pos[i][0]), cell(pos[i][2]))].push_back(int(i));
    }
    std::vector<int> nearest(joint.size(), -1);
    std::vector<float> nd(joint.size(), kFar * kFar);
    for (size_t i = 0; i < joint.size(); ++i) {
        const int pl = corners_[size_t(joint[i])].placement;
        for (int64_t gx = cell(pos[i][0]) - 1; gx <= cell(pos[i][0]) + 1; ++gx)
            for (int64_t gz = cell(pos[i][2]) - 1; gz <= cell(pos[i][2]) + 1; ++gz) {
                const auto it = grid.find(key(gx, gz));
                if (it == grid.end()) continue;
                for (const int j : it->second) {
                    if (corners_[size_t(joint[size_t(j)])].placement == pl) continue;
                    const float d = dist2(pos[i], pos[size_t(j)]);
                    if (d < nd[i]) {
                        nd[i] = d;
                        nearest[i] = j;
                    }
                }
            }
    }
    std::vector<std::pair<float, std::pair<int, int>>> found;
    for (size_t i = 0; i < joint.size(); ++i) {
        const int j = nearest[i];
        if (j < 0 || nearest[size_t(j)] != int(i) || j < int(i) || nd[i] <= min_gap * min_gap) continue;
        found.push_back({nd[i], {joint[i], joint[size_t(j)]}});
    }
    std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    for (const auto& f : found) gaps_.push_back(f.second);
    if (gap_at_ >= int(gaps_.size())) gap_at_ = -1;
}

bool TrackEditor::select_gap(int dir, std::array<float, 3>& middle) {
    if (gaps_.empty()) return false;
    const int n = int(gaps_.size());
    // (road locked: only the gaps with a corner that is not the road's)
    const auto open = [&](int g) { return !road_locked_ || !corners_[size_t(gaps_[size_t(g)].first)].road || !corners_[size_t(gaps_[size_t(g)].second)].road; };
    int tries = 0;
    do {
        gap_at_ = gap_at_ < 0 ? (dir >= 0 ? 0 : n - 1) : ((gap_at_ + (dir >= 0 ? 1 : -1)) % n + n) % n;
    } while (!open(gap_at_) && ++tries < n);
    if (!open(gap_at_)) return false;
    const auto [a, b] = gaps_[size_t(gap_at_)];
    selection_.clear();
    for (const int c : {a, b})
        if (!(road_locked_ && corners_[size_t(c)].road)) selection_.push_back({c});
    const auto pa = position(a), pb = position(b);
    middle = {(pa[0] + pb[0]) * 0.5f, (pa[1] + pb[1]) * 0.5f, (pa[2] + pb[2]) * 0.5f};
    return true;
}

// A face's outline in the picture (x, y, 1/depth per corner), its part behind the eye cut away
// at the near plane. Empty when none of it is in front or a corner is not a corner of the editor's.
std::vector<std::array<float, 3>> TrackEditor::face_on_screen(const ScreenProjection& project, const FaceRef& drawn) const {
    std::vector<std::array<float, 3>> out;
    if (drawn.placement < 0 || size_t(drawn.placement) >= track_.placements.size()) return out;
    const Model& m = drawn_model(track_, size_t(drawn.placement));
    if (size_t(drawn.part) >= m.parts.size()) return out;
    const Part& part = m.parts[size_t(drawn.part)];
    if (size_t(drawn.face) >= part.faces.size()) return out;
    const Face& f = part.faces[size_t(drawn.face)];
    std::vector<std::array<float, 3>> cam;
    for (size_t i = 0; i < f.count; ++i) {
        const auto it = index_.find({drawn.placement, spot_of(part, part.vertices[f.vtx[i]])});
        if (it == index_.end()) return out;
        const auto p = position(it->second);
        std::array<float, 3> q;
        project.to_camera(p[0], p[1], p[2], q[0], q[1], q[2]);
        cam.push_back(q);
    }
    const float limit = -ScreenProjection::near_plane();
    for (size_t i = 0; i < cam.size(); ++i) {
        const auto &a = cam[i], &b = cam[(i + 1) % cam.size()];
        const bool ia = a[2] <= limit, ib = b[2] <= limit;
        std::array<float, 3> s;
        if (ia) {
            project.to_screen(a[0], a[1], a[2], s[0], s[1], s[2]);
            out.push_back(s);
        }
        if (ia != ib) {
            const float t = (limit - a[2]) / (b[2] - a[2]);
            project.to_screen(a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, limit, s[0], s[1], s[2]);
            out.push_back(s);
        }
    }
    if (out.size() < 3) out.clear();
    return out;
}

void TrackEditor::draw_overlay(const Camera& cam, Framebuffer& fb, const Renderer* depth, int hover_corner, int hover_edge,
                               const Colors& colors, float range, float mx, float my, const FaceRef& lit_face, float lit) const {
    const ScreenProjection project(cam, fb);
    const int w = fb.width(), h = fb.height();
    // the face under the mouse lighter, where it is in sight
    if (const int level = int(std::lround(lit * float(colors.lighter.size()))); level > 0 && lit_face.placement >= 0 &&
                                                                                 size_t(lit_face.placement) < track_.placements.size()) {
        const auto& table = colors.lighter[size_t(level - 1)];
        const auto poly = face_on_screen(project, lit_face);
        const float* depths = depth ? depth->depths() : nullptr;
        for (size_t k = 1; k + 1 < poly.size(); ++k) {
            const auto &A = poly[0], &B = poly[k], &C = poly[k + 1];
            const float ax = A[0], ay = A[1], bx = B[0], by = B[1], cx = C[0], cy = C[1];
            const float area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
            if (std::fabs(area) < 1e-3f) continue;
            // (a row at a time: the span between the edges, 1/depth along it as a plane in the picture)
            const float gx = ((B[2] - A[2]) * (cy - ay) - (C[2] - A[2]) * (by - ay)) / area;
            const float gy = ((C[2] - A[2]) * (bx - ax) - (B[2] - A[2]) * (cx - ax)) / area;
            const float xs3[3] = {ax, bx, cx}, ys3[3] = {ay, by, cy};
            const int y0 = std::max(0, int(std::ceil(std::min({ay, by, cy}) - 0.5f))), y1 = std::min(h - 1, int(std::floor(std::max({ay, by, cy}) - 0.5f)));
            for (int y = y0; y <= y1; ++y) {
                const float py = float(y) + 0.5f;
                float lo = 1e30f, hi = -1e30f;
                for (int e = 0; e < 3; ++e) {
                    const float y_a = ys3[e], y_b = ys3[(e + 1) % 3];
                    if ((py < y_a) == (py < y_b)) continue;
                    const float x = xs3[e] + (xs3[(e + 1) % 3] - xs3[e]) * (py - y_a) / (y_b - y_a);
                    lo = std::min(lo, x), hi = std::max(hi, x);
                }
                const int x0 = std::max(0, int(std::ceil(lo - 0.5f))), x1 = std::min(w - 1, int(std::floor(hi - 0.5f)));
                float iz = A[2] + gx * (float(x0) + 0.5f - ax) + gy * (py - ay);
                const float* drow = depths ? depths + size_t(y) * size_t(w) : nullptr;
                uint8_t* row = &fb.at(0, y);
                for (int x = x0; x <= x1; ++x, iz += gx)
                    if (!drow || std::fabs(drow[x]) <= iz * 1.01f) row[x] = table[row[x]];  // (nothing nearer drawn there)
            }
        }
    }
    const int unit = std::max(1, h / 360);  // mark size, in pixels
    auto plot = [&](int x, int y, uint8_t c) {
        if (x >= 0 && y >= 0 && x < w && y < h) fb.at(x, y) = c;
    };
    auto box = [&](float sx, float sy, int r, uint8_t c, bool filled) {
        const int x0 = int(std::lround(sx)), y0 = int(std::lround(sy));
        for (int y = -r; y <= r; ++y)
            for (int x = -r; x <= r; ++x)
                if (filled || std::abs(x) == r || std::abs(y) == r) plot(x0 + x, y0 + y, c);
    };
    auto line = [&](float x0, float y0, float x1, float y1, uint8_t c) {
        const int steps = int(std::max(std::fabs(x1 - x0), std::fabs(y1 - y0))) + 1;
        if (steps > 8192) return;
        for (int i = 0; i <= steps; ++i) {
            const float t = float(i) / float(steps);
            const int x = to_pixel(x0 + (x1 - x0) * t), y = to_pixel(y0 + (y1 - y0) * t);
            for (int k = 0; k < unit; ++k) plot(x + k, y, c);
        }
    };
    auto near_eye = [&](const std::array<float, 3>& p) {
        return std::fabs(p[0] - cam.x) < range && std::fabs(p[1] - cam.y) < range && std::fabs(p[2] - cam.z) < range;
    };
    auto edge = [&](int a, int b, uint8_t c) {
        const auto pa = position(a), pb = position(b);
        float ax, ay, az, bx, by, bz;
        if (project(pa[0], pa[1], pa[2], ax, ay, az) && project(pb[0], pb[1], pb[2], bx, by, bz))
            line(ax, ay, bx, by, c);
    };
    // a face shaded (every fourth pixel on a slant) and outlined
    auto shade = [&](int placement, int part_index, int face, uint8_t c) {
        const auto poly = face_on_screen(project, {placement, part_index, face});
        if (poly.size() < 3 || poly.size() > 64) return;
        float xs[64], ys[64];
        for (size_t i = 0; i < poly.size(); ++i) xs[i] = poly[i][0], ys[i] = poly[i][1];
        const int n = int(poly.size());
        float top = ys[0], bottom = ys[0];
        for (int i = 1; i < n; ++i) top = std::min(top, ys[i]), bottom = std::max(bottom, ys[i]);
        for (int y = std::max(0, int(std::ceil(top))); y <= std::min(h - 1, int(std::floor(bottom))); ++y) {
            float lo = 1e9f, hi = -1e9f;
            for (int i = 0; i < n; ++i) {
                const float y0 = ys[i], y1 = ys[(i + 1) % n];
                if ((float(y) < std::min(y0, y1)) || (float(y) > std::max(y0, y1)) || y0 == y1) continue;
                const float x = xs[i] + (xs[(i + 1) % n] - xs[i]) * (float(y) - y0) / (y1 - y0);
                lo = std::min(lo, x), hi = std::max(hi, x);
            }
            for (int x = std::max(0, int(std::ceil(lo))); x <= std::min(w - 1, int(std::floor(hi))); ++x)
                if ((x + y) % 6 == 0) plot(x, y, c);
        }
        for (int i = 0; i < n; ++i) line(xs[i], ys[i], xs[(i + 1) % n], ys[(i + 1) % n], c);
    };
    const std::vector<Mark> ms = marks(cam, fb, depth, mx, my);
    std::unordered_map<int, size_t> mark_of;
    for (size_t i = 0; i < ms.size(); ++i) mark_of[ms[i].corner] = i;
    // where a corner's mark is
    auto at = [&](int c, float& sx, float& sy) {
        if (const auto it = mark_of.find(c); it != mark_of.end()) {
            sx = ms[it->second].x, sy = ms[it->second].y;
            return true;
        }
        const auto p = position(c);
        float iz;
        return project(p[0], p[1], p[2], sx, sy, iz);
    };
    // the faces of the corner under the mouse, and of picked single corners (a few)
    size_t picked = 0;
    for (const auto& item : selection_) picked += item.size();
    if (picked <= 12)
        for (const auto& item : selection_)
            if (item.size() == 1)
                for (const auto& [part, face] : faces_of(item[0])) shade(corners_[size_t(item[0])].placement, part, face, colors.selected);
    if (hover_corner >= 0 && size_t(hover_corner) < corners_.size())
        for (const auto& [part, face] : faces_of(hover_corner)) shade(corners_[size_t(hover_corner)].placement, part, face, colors.hover);
    // the corners where pieces meet, near the eye and in sight; crowds fanned out, each with lines
    // to the corners next to it on its faces
    std::vector<int> ends;
    // the faces of each vertex, worked out once a part (a crowd is mostly of one piece)
    std::map<std::pair<int, int>, std::vector<std::vector<int>>> faces_at;
    const auto faces_of_vertex = [&](const Model& m, int placement, int part) -> const std::vector<std::vector<int>>& {
        auto [it, fresh] = faces_at.try_emplace({placement, part});
        if (fresh) {
            const Part& q = m.parts[size_t(part)];
            it->second.resize(q.vertices.size());
            for (size_t fi = 0; fi < q.faces.size(); ++fi)
                for (size_t i = 0; q.faces[fi].count >= 3 && i < q.faces[fi].count; ++i)
                    if (q.faces[fi].vtx[i] < q.vertices.size()) it->second[q.faces[fi].vtx[i]].push_back(int(fi));
        }
        return it->second;
    };
    for (const Mark& k : ms) {
        if (k.fanned >= 0) {
            const uint8_t c = colors.fan[size_t(k.fanned) % colors.fan.size()];
            const EditCorner& ec = corners_[size_t(k.corner)];
            const Model& m = drawn_model(track_, size_t(ec.placement));
            ends.clear();
            for (const auto& [part_index, vertex] : ec.vertices) {
                if (part_index >= m.parts.size()) continue;
                const Part& part = m.parts[part_index];
                const auto& at_vertex = faces_of_vertex(m, ec.placement, part_index);
                if (vertex >= at_vertex.size()) continue;
                for (const int face : at_vertex[vertex]) {
                    const Face& f = part.faces[size_t(face)];
                    for (size_t i = 0; i < f.count; ++i) {
                        if (spot_of(part, part.vertices[f.vtx[i]]) != ec.spot) continue;
                        for (const size_t j : {(i + 1) % f.count, (i + f.count - 1) % f.count}) {
                            const auto it = index_.find({ec.placement, spot_of(part, part.vertices[f.vtx[j]])});
                            // (an edge is on two faces: once)
                            if (it == index_.end() || std::find(ends.begin(), ends.end(), it->second) != ends.end()) continue;
                            ends.push_back(it->second);
                            const auto p = position(it->second);
                            float sx, sy, iz;
                            if (project(p[0], p[1], p[2], sx, sy, iz)) line(k.x, k.y, sx, sy, c);
                        }
                    }
                }
            }
            box(k.cx, k.cy, 0, colors.shadow, true);
            box(k.x, k.y, unit + 2, colors.shadow, false);
            box(k.x, k.y, unit + 1, c, true);
            continue;
        }
        if (!corners_[size_t(k.corner)].open || !k.seen || !near_eye(position(k.corner))) continue;
        box(k.x, k.y, unit + 2, colors.shadow, false);
        box(k.x, k.y, unit + 1, colors.corner, true);
    }
    // the open gaps nearby
    for (const auto& [a, b] : gaps_) {
        const auto pa = position(a);
        if (!near_eye(pa)) continue;
        edge(a, b, colors.gap);
        float sx, sy, iz;
        if (project(pa[0], pa[1], pa[2], sx, sy, iz)) box(sx, sy, 2 * unit, colors.gap, false);
    }
    if (hover_edge >= 0 && size_t(hover_edge) < edges_.size()) edge(edges_[size_t(hover_edge)].first, edges_[size_t(hover_edge)].second, colors.hover);
    for (const auto& item : selection_) {
        if (item.size() == 2) edge(item[0], item[1], colors.selected);
        for (const int c : item) {
            float sx, sy;
            if (at(c, sx, sy)) box(sx, sy, 2 * unit, colors.selected, true);
        }
    }
    if (hover_corner >= 0 && size_t(hover_corner) < corners_.size()) {
        float sx, sy;
        if (at(hover_corner, sx, sy)) {
            box(sx, sy, 3 * unit, colors.hover, false);
            box(sx, sy, 3 * unit + 1, colors.shadow, false);
        }
    }
}

void draw_wireframe(const Track& t, const Camera& cam, Framebuffer& fb, const Renderer* depth, const TrackEditor::Colors& colors,
                    bool see_through, float range) {
    const ScreenProjection project(cam, fb);
    const int w = fb.width(), h = fb.height();
    const auto line = [&](std::array<float, 3> a, std::array<float, 3> b, uint8_t c) {
        float ax, ay, az, bx, by, bz;
        bool pa = project(a[0], a[1], a[2], ax, ay, az), pb = project(b[0], b[1], b[2], bx, by, bz);
        if (!pa && !pb) return;
        if (!pa || !pb) {
            // the end behind the eye brought to the near plane
            std::array<float, 3> in = pa ? a : b, out = pa ? b : a;
            for (int i = 0; i < 14; ++i) {
                const std::array<float, 3> m{(in[0] + out[0]) * 0.5f, (in[1] + out[1]) * 0.5f, (in[2] + out[2]) * 0.5f};
                float x, y, z;
                (project(m[0], m[1], m[2], x, y, z) ? in : out) = m;
            }
            if (!pa) project(in[0], in[1], in[2], ax, ay, az);
            else project(in[0], in[1], in[2], bx, by, bz);
        }
        // to the picture (Liang-Barsky)
        float t0 = 0, t1 = 1;
        const float dx = bx - ax, dy = by - ay;
        const auto clip = [&](float p, float q) {
            if (p == 0) return q >= 0;
            const float r = q / p;
            if (p < 0) t0 = std::max(t0, r);
            else t1 = std::min(t1, r);
            return t0 <= t1;
        };
        if (!clip(-dx, ax) || !clip(dx, float(w - 1) - ax) || !clip(-dy, ay) || !clip(dy, float(h - 1) - ay)) return;
        const int steps = int(std::max(std::fabs(dx), std::fabs(dy)) * (t1 - t0)) + 1;
        for (int i = 0; i <= steps; ++i) {
            const float s = t0 + (t1 - t0) * float(i) / float(steps);
            const int x = to_pixel(ax + dx * s), y = to_pixel(ay + dy * s);
            if (x < 0 || y < 0 || x >= w || y >= h) continue;
            if (!see_through && !in_sight(depth, float(x), float(y), az + (bz - az) * s)) continue;
            fb.at(x, y) = c;
        }
    };
    std::vector<std::array<float, 3>> pos;
    std::vector<std::pair<uint32_t, uint32_t>> sides;
    for (size_t pi = 0; pi < t.placements.size(); ++pi) {
        const Placement& p = t.placements[pi];
        if (p.object < 0 || size_t(p.object) >= t.objects.size()) continue;
        if (std::fabs(float(p.x) - cam.x) > range || std::fabs(float(p.z) - cam.z) > range) continue;
        const Model& m = drawn_model(t, pi);
        const bool special = m.draw_class > 0 || (pi < t.depth_object.size() && t.depth_object[pi] >= 0);
        const Mat3 r = rotation_of(p);
        for (size_t qi = 0; qi < m.parts.size(); ++qi) {
            const Part& part = m.parts[qi];
            if (!still_part(part)) continue;
            pos.resize(part.vertices.size());
            for (size_t i = 0; i < pos.size(); ++i) {
                const auto s = spot_of(part, part.vertices[i]);
                pos[i] = {float(s[0]), float(s[1]), float(s[2])};
            }
            if (pi < t.welds.size())
                for (const VertexShift& v : t.welds[pi])
                    if (v.part == qi && v.vertex < pos.size()) {
                        pos[v.vertex][0] += v.dx;
                        pos[v.vertex][1] += v.dy;
                        pos[v.vertex][2] += v.dz;
                    }
            for (auto& q : pos) {
                q = turn(r, q[0], q[1], q[2]);
                q = {q[0] + float(p.x), q[1] + float(p.y), q[2] + float(p.z)};
            }
            const uint8_t c = special ? colors.hover : colors.corner;
            // each edge once: its corners, lower first, and as the first face has them
            sides.clear();
            for (const Face& f : part.faces) {
                if (f.count < 3) continue;
                for (size_t i = 0; i < f.count; ++i) {
                    const uint16_t a = f.vtx[i], b = f.vtx[(i + 1) % f.count];
                    if (a >= pos.size() || b >= pos.size()) continue;
                    sides.push_back({uint32_t(std::min(a, b)) << 16 | std::max(a, b), uint32_t(a) << 16 | b});
                }
                // (a bent face is drawn as triangles round its first corner)
                if (f.folded)
                    for (size_t i = 2; i + 1 < f.count; ++i)
                        if (f.vtx[0] < pos.size() && f.vtx[i] < pos.size()) line(pos[f.vtx[0]], pos[f.vtx[i]], c);
            }
            std::stable_sort(sides.begin(), sides.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
            for (size_t i = 0; i < sides.size(); ++i)
                if (i == 0 || sides[i].first != sides[i - 1].first) line(pos[sides[i].second >> 16], pos[sides[i].second & 0xffff], c);
        }
    }
}

TrackEditor::Colors overlay_colors(const Palette& palette, bool lighter) {
    auto nearest = [&](int r, int g, int b) {
        int best = 0, bd = 1 << 30;
        for (int i = 0; i < 256; ++i) {
            const int dr = palette[size_t(i)].r - r, dg = palette[size_t(i)].g - g, db = palette[size_t(i)].b - b;
            const int d = dr * dr + dg * dg + db * db;
            if (d < bd) {
                bd = d;
                best = i;
            }
        }
        return uint8_t(best);
    };
    TrackEditor::Colors c;
    c.corner = nearest(255, 255, 255);
    c.hover = nearest(255, 255, 0);
    c.selected = nearest(0, 255, 0);
    c.gap = nearest(255, 0, 0);
    c.shadow = nearest(0, 0, 0);
    c.fan = {nearest(0, 255, 255), nearest(255, 0, 255), nearest(255, 140, 0), nearest(80, 140, 255), nearest(255, 120, 160), nearest(160, 255, 80)};
    // (up to half way to white, and never darker: the nearest colour of the palette that is not)
    c.lighter.resize(lighter ? 6 : 0);
    for (size_t k = 0; k < c.lighter.size(); ++k)
        for (int i = 0; i < 256; ++i) {
            const auto& q = palette[size_t(i)];
            const float t = 0.5f * float(k + 1) / float(c.lighter.size());
            const int r = q.r + int(float(255 - q.r) * t), g = q.g + int(float(255 - q.g) * t), b = q.b + int(float(255 - q.b) * t);
            int best = i, bd = 1 << 30;
            for (int j = 0; j < 256; ++j) {
                const auto& o = palette[size_t(j)];
                if (o.r + o.g + o.b < q.r + q.g + q.b) continue;
                const int dr = o.r - r, dg = o.g - g, db = o.b - b, d = dr * dr + dg * dg + db * db;
                if (d < bd) bd = d, best = j;
            }
            c.lighter[k][size_t(i)] = uint8_t(best);
        }
    return c;
}

} // namespace scr

namespace scr {
namespace {
// A 5 x 7 pixel font for the edit mode's notes: each glyph 7 rows, bit 4 the leftmost pixel.
struct Glyph {
    char c;
    uint8_t rows[7];
};
constexpr Glyph kGlyphs[] = {
    {'A', {14, 17, 17, 31, 17, 17, 17}}, {'B', {30, 17, 17, 30, 17, 17, 30}}, {'C', {14, 17, 16, 16, 16, 17, 14}},
    {'D', {30, 17, 17, 17, 17, 17, 30}}, {'E', {31, 16, 16, 30, 16, 16, 31}}, {'F', {31, 16, 16, 30, 16, 16, 16}},
    {'G', {14, 17, 16, 23, 17, 17, 15}}, {'H', {17, 17, 17, 31, 17, 17, 17}}, {'I', {14, 4, 4, 4, 4, 4, 14}},
    {'J', {7, 2, 2, 2, 2, 18, 12}},      {'K', {17, 18, 20, 24, 20, 18, 17}}, {'L', {16, 16, 16, 16, 16, 16, 31}},
    {'M', {17, 27, 21, 21, 17, 17, 17}}, {'N', {17, 17, 25, 21, 19, 17, 17}}, {'O', {14, 17, 17, 17, 17, 17, 14}},
    {'P', {30, 17, 17, 30, 16, 16, 16}}, {'Q', {14, 17, 17, 17, 21, 18, 13}}, {'R', {30, 17, 17, 30, 20, 18, 17}},
    {'S', {15, 16, 16, 14, 1, 1, 30}},   {'T', {31, 4, 4, 4, 4, 4, 4}},       {'U', {17, 17, 17, 17, 17, 17, 14}},
    {'V', {17, 17, 17, 17, 17, 10, 4}},  {'W', {17, 17, 17, 21, 21, 21, 10}}, {'X', {17, 17, 10, 4, 10, 17, 17}},
    {'Y', {17, 17, 10, 4, 4, 4, 4}},     {'Z', {31, 1, 2, 4, 8, 16, 31}},     {'0', {14, 17, 19, 21, 25, 17, 14}},
    {'1', {4, 12, 4, 4, 4, 4, 14}},      {'2', {14, 17, 1, 2, 4, 8, 31}},     {'3', {31, 2, 4, 2, 1, 17, 14}},
    {'4', {2, 6, 10, 18, 31, 2, 2}},     {'5', {31, 16, 30, 1, 1, 17, 14}},   {'6', {6, 8, 16, 30, 17, 17, 14}},
    {'7', {31, 1, 2, 4, 8, 8, 8}},       {'8', {14, 17, 17, 14, 17, 17, 14}}, {'9', {14, 17, 17, 15, 1, 2, 12}},
    {'.', {0, 0, 0, 0, 0, 12, 12}},      {',', {0, 0, 0, 0, 12, 4, 8}},       {':', {0, 12, 12, 0, 12, 12, 0}},
    {'/', {1, 1, 2, 4, 8, 16, 16}},      {'\\', {16, 16, 8, 4, 2, 1, 1}},     {'(', {2, 4, 8, 8, 8, 4, 2}},
    {')', {8, 4, 2, 2, 2, 4, 8}},        {'+', {0, 4, 4, 31, 4, 4, 0}},       {'-', {0, 0, 0, 31, 0, 0, 0}},
    {'=', {0, 0, 31, 0, 31, 0, 0}},      {'_', {0, 0, 0, 0, 0, 0, 31}},       {'?', {14, 17, 1, 2, 4, 0, 4}},
    {'[', {14, 8, 8, 8, 8, 8, 14}},      {']', {14, 2, 2, 2, 2, 2, 14}},      {';', {0, 12, 12, 0, 12, 4, 8}},
    {'\'', {4, 4, 8, 0, 0, 0, 0}},       {'!', {4, 4, 4, 4, 4, 0, 4}},
};
} // namespace

void draw_overlay_text(Framebuffer& fb, int x, int y, const std::string& text, uint8_t color, uint8_t shadow, int scale) {
    auto plot = [&](int px, int py, uint8_t c) {
        for (int dy = 0; dy < scale; ++dy)
            for (int dx = 0; dx < scale; ++dx) {
                const int fx = px + dx, fy = py + dy;
                if (fx < 0 || fy < 0 || fx >= fb.width() || fy >= fb.height()) continue;
                fb.at(fx, fy) = c;
                fb.touch(fx, fy, fx + 1, fy + 1);
                fb.erase_plane(fx, fy, fx + 1, fy + 1);
                if (uint8_t* cover = fb.cover()) cover[size_t(fy) * size_t(fb.width()) + size_t(fx)] = Framebuffer::kCovered;
            }
    };
    for (const char raw : text) {
        const char c = raw >= 'a' && raw <= 'z' ? char(raw - 'a' + 'A') : raw;
        if (c != ' ') {
            const Glyph* g = nullptr;
            for (const Glyph& k : kGlyphs)
                if (k.c == c) g = &k;
            if (!g) g = &kGlyphs[std::size(kGlyphs) - 6];  // '?'
            for (int pass = 0; pass < 2; ++pass)  // a shadow down and to the right, then the letter
                for (int r = 0; r < 7; ++r)
                    for (int b = 0; b < 5; ++b)
                        if ((g->rows[r] >> (4 - b)) & 1) plot(x + (b + 1 - pass) * scale, y + (r + 1 - pass) * scale, pass ? color : shadow);
        }
        x += 6 * scale;
    }
}

} // namespace scr
