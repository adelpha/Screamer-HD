#include "../debug_report.h"
// depthcheck: finds where a track needs the renderer's depth tricks. Cameras are put all along
// the road and every view is worked out several ways:
//
//   tricks   as the renderer draws it now
//   depth    by real depth alone (the edges that reach over cracks kept)
//   order    as the original orders it: objects far to near by the distance of their position
//            (vis_sort_cells), their parts and faces in the file's order, no depth at all
//   and with each trick alone taken away
//
// A pixel counts where "tricks" and "depth" show visibly different colours. It is
//   needed     if the original's order shows what the tricks show: the track relies on the
//              order there, and depth alone needs its geometry changed
//   wrong      if the original's order shows what depth shows: the trick does harm there
//   unclear    otherwise
//
//   OUT/<track>.csv      every pair of model parts that differ, by pixels
//   OUT/<track>_N.png    the worst views: tricks, depth, the original's order, and the pixels
//                        (red needed, green wrong, yellow unclear, blue:
//                        both differ from the original's order)
//
// With --pure or --patch FILE, "depth" is what the renderer draws by depth alone
// (Renderer::set_pure_depth, with the pure edits of the file: core/track_edit.h). --fix FILE
// writes edits that end the cliff walls under the road they carry, whose surface they stick through.
//
// Usage: depthcheck TRACK [--data DIR] [--out DIR] [--step UNITS] [--images N] [--camera x,y,z,yaw,pitch,roll]
//        [--rank-order] [--pure] [--patch FILE] [--fix FILE]

#include "core/gamedata.h"
#include "core/image.h"
#include "core/render3d.h"
#include "core/track.h"
#include "core/track_edit.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

namespace fs = std::filesystem;
using namespace scr;

namespace {

constexpr int kW = 384, kH = 216;
constexpr float kClassBias[5] = {0.0f, 6000.0f, 3200.0f, 24000.0f, 800.0f};  // (Renderer::draw_placement_range)
constexpr int kClassKey[5] = {0, -1500, -800, -6000, -200};                  // (vis_sort_cells)

enum Variant { kTricks, kDepth, kNoFlat, kNoClass, kNoStrip, kNoSeal, kNoTie, kOrder, kVariants };
const char* const kTrickName[] = {"flat ground", "draw class", "painted lines", "edges", "tie rule", "several", "order only"};
const char* const kVerdictName[] = {"needed", "wrong", "unclear"};

struct Pixel {
    float iz = 0;       // as tested
    float real = 0;     // without any bias
    int32_t face = -1;  // index into View::faces (-1: sky)
    uint8_t color = 0;
};
struct FaceId {
    int32_t placement;
    uint16_t part, face;
    bool operator==(const FaceId&) const = default;
};
struct View {
    std::vector<FaceId> faces;
    const Track* track = nullptr;
    bool sheets_alike = false;  // (a patched track: one ground sheet is as good as another)
    bool sheet(int32_t face) const {
        return face >= 0 && track->objects[size_t(track->placements[size_t(faces[size_t(face)].placement)].object)].draw_class == 3;
    }
    std::vector<Pixel> px[kVariants];
};

struct Key {
    int32_t pa, pb;  // placements
    uint16_t qa, qb; // parts
    uint8_t trick, verdict;
    bool operator<(const Key& o) const {
        return std::tie(pa, pb, qa, qb, trick, verdict) < std::tie(o.pa, o.pb, o.qa, o.qb, o.trick, o.verdict);
    }
};
// A face that has to be changed for depth alone to show what the original does.
struct FaceStat {
    int64_t pixels = 0;
    int views = 0, last_cam = -1;
};
using FaceKey = std::tuple<int32_t, uint16_t, uint16_t>;
struct Stat {
    int64_t pixels = 0;
    int cameras = 0;
    int worst = 0, worst_cam = -1;
    double gap = 0;  // sum over pixels of how much further away what the tricks show is
    float max_gap = 0;
};

// A triangle into one variant's pixels.
struct Raster {
    const Track& track;
    Palette pal;

    static uint8_t texel(const detail::Fill& f, float u, float v) {
        int iu = int(std::floor(u)), iv = int(std::floor(v));
        if (f.clamp_uv) {
            iu = std::clamp(iu, 0, f.width - 1);
            iv = std::clamp(iv, 0, f.height - 1);
        } else {
            iu = ((iu % f.width) + f.width) % f.width;
            iv = ((iv % f.height) + f.height) % f.height;
        }
        return f.texels[size_t(iv) * 256 + size_t(iu)];
    }

    void tri(View& view, int x0, int x1, int y0, int y1, const detail::Tri& t, const detail::Fill& f, int32_t face, const float* bias, bool order, bool pure = false) const {
        const float area = (t.b.x - t.a.x) * (t.c.y - t.a.y) - (t.b.y - t.a.y) * (t.c.x - t.a.x);
        const float inv = 1.0f / area;
        float e[3] = {0, 0, 0};
        if (f.edge_slack > 0) detail::tri_edge_slack(t, f.edge_slack, area, e);
        const bool textured = f.mode != int(detail::FillMode::Flat) && f.texels && f.use_texels && f.width > 0;
        const bool behind = f.seal_behind && (e[0] != 0 || e[1] != 0 || e[2] != 0);
        for (int y = std::max(y0, t.y0); y <= std::min(y1, t.y1); ++y)
            for (int x = std::max(x0, t.x0); x <= std::min(x1, t.x1); ++x) {
                const float px = float(x) + 0.5f, py = float(y) + 0.5f;
                const float w0 = ((t.b.x - px) * (t.c.y - py) - (t.b.y - py) * (t.c.x - px)) * inv;
                const float w1 = ((t.c.x - px) * (t.a.y - py) - (t.c.y - py) * (t.a.x - px)) * inv;
                const float w2 = 1.0f - w0 - w1;
                if (!(w0 >= e[0] && w1 >= e[1] && w2 >= e[2])) continue;
                const bool inner = w0 >= 0 && w1 >= 0 && w2 >= 0;
                const float iz = w0 * t.a.iz + w1 * t.b.iz + w2 * t.c.iz;
                if (iz <= 0) continue;
                uint8_t c = f.flat;
                if (textured) {
                    const float d = 1.0f / iz;
                    c = texel(f, (w0 * t.a.uz + w1 * t.b.uz + w2 * t.c.uz) * d, (w0 * t.a.vz + w1 * t.b.vz + w2 * t.c.vz) * d);
                    if (c == 0 && f.mode == int(detail::FillMode::Transparent)) continue;
                }
                const size_t at = size_t(y) * kW + size_t(x);
                if (order) {
                    if (inner) view.px[kOrder][at] = {iz, iz, face, c};
                    continue;
                }
                if (pure) {
                    float z = f.depth_bias != 0 ? iz / std::max(1e-3f, 1.0f - f.depth_bias * iz) : iz;
                    if (behind && !inner) z *= 0.995f;
                    Pixel& p = view.px[kDepth][at];
                    if (z * 1.0005f >= p.iz) p = {z, iz, face, c};
                    continue;
                }
                for (int v = 0; v < kOrder; ++v) {
                    if (v == kNoSeal && !inner) continue;
                    float z = bias[v] != 0 ? iz / std::max(1e-3f, 1.0f - bias[v] * iz) : iz;
                    if (behind && !inner) z *= 0.995f;
                    Pixel& p = view.px[v][at];
                    const float tie = v == kDepth || v == kNoTie ? 1.0f : 1.0005f;
                    if (!(z * tie >= p.iz)) continue;
                    p = {z, iz, face, c};
                }
            }
    }
};

class Sink : public SceneSink {
public:
    Sink(const Track& t) : raster{t, t.palette}, track(t) {}
    Raster raster;
    const Track& track;
    View view;
    bool pure = false;  // the second drawing, by depth alone: only View::px[kDepth]

    void draw_scene(const SceneFrame& frame) override {
        struct Ref {
            const detail::Tri* tri;
            const detail::Fill* fill;
            int32_t face;
            int key;
            int32_t placement, list_pos;
            float part_key;
        };
        if (!pure) {
            view.faces.clear();
            for (auto& p : view.px) p.assign(size_t(kW) * kH, Pixel{});
        } else {
            view.px[kDepth].assign(size_t(kW) * kH, Pixel{});
        }
        std::vector<Ref> refs;
        for (const SceneBatch& b : frame.batches) {
            if (b.kind == SceneBatch::Deferred || !b.sources) continue;
            uint32_t last = UINT32_MAX;
            int32_t face = -1;
            float bias[kVariants]{};
            int key = 0;
            for (size_t i = 0; i < b.tri_count; ++i) {
                const detail::Tri& t = b.tris[i];
                const detail::Fill& f = b.fills[t.fill];
                const FillSource& s = b.sources[t.fill];
                if (s.placement < 0) continue;
                if (t.fill != last) {
                    last = t.fill;
                    face = int32_t(view.faces.size());
                    view.faces.push_back({s.placement, s.part, s.face});
                    const Placement& p = track.placements[size_t(s.placement)];
                    const Model& m = track.objects[size_t(p.object)];
                    const float flat = p.slot != 0 && m.flat && float(p.y + m.flat_y) < frame.cam->y ? -kFlatGroundBias : 0.0f;
                    const float cls = m.draw_class >= 1 && m.draw_class <= 4 ? -kClassBias[m.draw_class] : 0.0f;
                    const float strip = f.depth_bias - s.bias;
                    bias[kTricks] = bias[kNoSeal] = bias[kNoTie] = f.depth_bias;
                    bias[kDepth] = 0;
                    bias[kNoFlat] = f.depth_bias - s.bias + cls;
                    bias[kNoClass] = f.depth_bias - s.bias + flat;
                    bias[kNoStrip] = f.depth_bias - strip;
                    const double dx = p.x - double(frame.cam->x), dy = p.y - double(frame.cam->y), dz = p.z - double(frame.cam->z);
                    key = -(int(std::sqrt((dx * dx + dy * dy + dz * dz) / 4.0)) >> 2);
                    if (m.draw_class >= 1 && m.draw_class <= 4) key += kClassKey[m.draw_class];
                }
                raster.tri(view, 0, kW - 1, 0, kH - 1, t, f, face, bias, false, pure);
                if (pure) continue;
                refs.push_back({&t, &f, face, key, s.placement, s.list_pos, s.part_key});
            }
        }
        std::stable_sort(refs.begin(), refs.end(), [](const Ref& a, const Ref& b) {
            return std::tie(a.key, a.placement, a.part_key, a.list_pos) < std::tie(b.key, b.placement, b.part_key, b.list_pos);
        });
        for (const Ref& r : refs) raster.tri(view, 0, kW - 1, 0, kH - 1, *r.tri, *r.fill, r.face, nullptr, true);
    }
};

struct Worker {
    const Track& track;
    Renderer renderer;
    Sink sink;
    Framebuffer fb{kW, kH};
    std::vector<uint8_t> verdicts;  // 0 none, 1 + verdict
    explicit Worker(const Track& t) : track(t), sink(t) {
        renderer.set_threads(1);
        renderer.set_sink(&sink);
        renderer.set_trace_sources(true);
        fb.palette() = t.palette;
        fb.wide = true;
    }
    bool pure = false;
    void draw(const Camera& cam) {
        sink.view.track = &track;
        sink.view.sheets_alike = pure;
        for (int pass = 0; pass < (pure ? 2 : 1); ++pass) {
            sink.pure = pass == 1;
            renderer.set_pure_depth(pass == 1);
            renderer.begin(track, cam, fb, 0, true);
            renderer.draw_placements();
            renderer.finish();
        }
    }
};

struct Totals {
    int64_t by[7][3]{};
    int64_t pixels = 0;
    std::map<FaceKey, FaceStat> faces;
};

bool close(const View& v, const Palette& pal, const Pixel& a, const Pixel& b) {
    if ((a.face < 0) != (b.face < 0)) return false;
    if (a.face == b.face) return true;
    if (a.face >= 0 && v.faces[size_t(a.face)] == v.faces[size_t(b.face)]) return true;
    if (v.sheets_alike && v.sheet(a.face) && v.sheet(b.face)) return true;
    const auto &p = pal[a.color], &q = pal[b.color];
    return std::abs(int(p.r) - q.r) + std::abs(int(p.g) - q.g) + std::abs(int(p.b) - q.b) <= 24;
}

int examine(Worker& w, const Camera& cam, int cam_index, std::map<Key, Stat>& stats, Totals& tot, int& order_found) {
    std::map<Key, std::pair<int, std::pair<double, float>>> here;
    const View& v = w.sink.view;
    const Palette& pal = w.track.palette;
    const Mat3 vm = view_matrix(cam);
    w.verdicts.assign(size_t(kW) * kH, 0);
    int found = 0;
    order_found = 0;
    for (size_t i = 0; i < size_t(kW) * kH; ++i) {
        const Pixel &a = v.px[kTricks][i], &b = v.px[kDepth][i], &o = v.px[kOrder][i];
        ++tot.pixels;
        if (close(v, pal, a, b)) {
            if (close(v, pal, a, o)) continue;
            // the original's order shows something else than both: its own mistakes, or more
            // that only its order hides
            const FaceId fa = a.face >= 0 ? v.faces[size_t(a.face)] : FaceId{-1, 0, 0}, fo = o.face >= 0 ? v.faces[size_t(o.face)] : FaceId{-1, 0, 0};
            w.verdicts[i] = 4;
            ++tot.by[6][2];
            const float gap = a.face >= 0 && o.face >= 0 ? 1.0f / a.real - 1.0f / o.real : 0.0f;
            auto& h = here[{fa.placement, fo.placement, fa.part, fo.part, 6, 2}];
            ++h.first;
            h.second.first += gap;
            h.second.second = std::min(h.second.second, gap);
            ++order_found;
            continue;
        }
        int trick = 5;
        for (int k = 0; k < 5; ++k)
            if (v.px[kNoFlat + k][i].face != a.face && !close(v, pal, v.px[kNoFlat + k][i], a)) {
                trick = k;
                break;
            }
        const bool sa = close(v, pal, o, a), sb = close(v, pal, o, b);
        const int verdict = sa && !sb ? 0 : sb && !sa ? 1 : 2;
        const FaceId fa = a.face >= 0 ? v.faces[size_t(a.face)] : FaceId{-1, 0, 0}, fb = b.face >= 0 ? v.faces[size_t(b.face)] : FaceId{-1, 0, 0};
        w.verdicts[i] = uint8_t(1 + verdict);
        ++tot.by[trick][verdict];
        ++found;
        // (real depths: what is shown by the tricks lies this much further than what hides it)
        if (verdict == 0 && b.face >= 0) {
            FaceStat& f = tot.faces[{fb.placement, fb.part, fb.face}];
            ++f.pixels;
            if (f.last_cam != cam_index) ++f.views;
            f.last_cam = cam_index;
        }
        const float gap = a.face >= 0 && b.face >= 0 ? 1.0f / a.real - 1.0f / b.real : 0.0f;
        auto& h = here[{fa.placement, fb.placement, fa.part, fb.part, uint8_t(trick), uint8_t(verdict)}];
        ++h.first;
        h.second.first += gap;
        h.second.second = std::max(h.second.second, gap);
    }
    for (const auto& [k, n] : here) {
        Stat& s = stats[k];
        s.pixels += n.first;
        ++s.cameras;
        s.gap += n.second.first;
        s.max_gap = std::max(s.max_gap, n.second.second);
        if (n.first > s.worst) {
            s.worst = n.first;
            s.worst_cam = cam_index;
        }
    }
    return found;
}

// The cliff walls (draw_class 3, upright) end under the road above them: their corners, where the
// nearest road within reach lies below them.
TrackEdits wall_cuts(const Track& t, const std::string& name) {
    TrackEdits e;
    e.track = name;
    e.placements = t.placements.size();
    for (size_t pl = 0; pl < t.placements.size(); ++pl) {
        const Placement& p = t.placements[pl];
        const Model& m = t.objects[size_t(p.object)];
        if (m.draw_class != 3) continue;
        const Mat3 rot = placement_rotation(float(p.ax), float(p.ay), float(p.az));
        for (const Part& part : m.parts) {
            if (part.angles != std::array<int32_t, 3>{} || !part.frames.empty()) continue;
            float top = -1e9f;
            for (const Vec3i16& v : part.vertices) top = std::max(top, float(v.y + part.offset[1] + p.y));
            for (const Face& f : part.faces) {
                if (std::abs(f.normal[1]) > 11500) continue;
                for (size_t i = 0; i < f.count; ++i) {
                    const Vec3i16& v = part.vertices[f.vtx[i]];
                    const std::array<int, 3> spot{v.x + part.offset[0], v.y + part.offset[1], v.z + part.offset[2]};
                    const auto& r = rot.m;
                    const float x = r[0][0] * float(spot[0]) + r[0][1] * float(spot[1]) + r[0][2] * float(spot[2]) + float(p.x);
                    const float y = r[1][0] * float(spot[0]) + r[1][1] * float(spot[1]) + r[1][2] * float(spot[2]) + float(p.y);
                    const float z = r[2][0] * float(spot[0]) + r[2][1] * float(spot[1]) + r[2][2] * float(spot[2]) + float(p.z);
                    float cap = -1e9f;
                    for (float d = 0; d <= 1600.0f && cap < -1e8f; d += 200.0f)
                        for (int a = 0; a < (d == 0 ? 1 : 16); ++a) {
                            const auto g = ground_height(t, x + std::cos(float(a) * 0.3927f) * d, z + std::sin(float(a) * 0.3927f) * d, top + 1.0f);
                            if (g && *g > top - 2000.0f) cap = std::max(cap, *g - 20.0f);
                        }
                    if (cap > -1e8f && y > cap) e.corners[{int(pl), spot}] = {0.0f, std::round(cap - y), 0.0f};
                }
            }
        }
    }
    return e;
}

void save_view(const Worker& w, const fs::path& path) {
    const int pw = kW * 2 + 4, ph = kH * 2 + 4;
    SurfacePtr s(SDL_CreateSurface(pw, ph, SDL_PIXELFORMAT_RGBA32));
    if (!s) return;
    std::memset(s->pixels, 255, size_t(s->pitch) * size_t(ph));
    const Palette& pal = w.track.palette;
    const auto put = [&](int ox, int oy, int variant, bool marks) {
        for (int y = 0; y < kH; ++y)
            for (int x = 0; x < kW; ++x) {
                const size_t i = size_t(y) * kW + size_t(x);
                const Pixel& p = w.sink.view.px[variant][i];
                uint8_t* o = static_cast<uint8_t*>(s->pixels) + (oy + y) * s->pitch + (ox + x) * 4;
                uint8_t c[3] = {170, 200, 255};
                if (p.face >= 0) {
                    c[0] = pal[p.color].r;
                    c[1] = pal[p.color].g;
                    c[2] = pal[p.color].b;
                }
                if (marks) {
                    for (uint8_t& k : c) k = uint8_t(k / 3);
                    const int m = w.verdicts[i];
                    if (m) {
                        c[0] = m == 2 || m == 4 ? 0 : 255;
                        c[1] = m == 1 || m == 4 ? 0 : 255;
                        c[2] = m == 4 ? 255 : 0;
                    }
                }
                std::memcpy(o, c, 3);
                o[3] = 255;
            }
    };
    put(0, 0, kTricks, false);
    put(kW + 4, 0, kDepth, false);
    put(0, kH + 4, kOrder, false);
    put(kW + 4, kH + 4, kTricks, true);
    save_image(s.get(), path.string());
}

std::string side(const Track& t, int32_t placement, uint16_t part) {
    if (placement < 0) return "sky,,,,";
    const Placement& p = t.placements[size_t(placement)];
    const Model& m = t.objects[size_t(p.object)];
    const std::string name = part < m.parts.size() ? m.parts[part].name : "?";
    return std::to_string(placement) + "," + std::to_string(p.object) + "," + name + "," + std::to_string(p.slot) + "," + std::to_string(m.draw_class) +
           (m.flat ? "f" : "");
}

} // namespace

int main(int argc, char** argv) {
    install_debug_report(true);
    std::string data, out = "artifacts/depthcheck", name, one;
    int step = 3000, images = 8;
    bool rank_order = false, pure = false;
    std::string patch_file, fix_file;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--data" && i + 1 < argc) data = argv[++i];
        else if (a == "--out" && i + 1 < argc) out = argv[++i];
        else if (a == "--step" && i + 1 < argc) step = std::max(100, std::atoi(argv[++i]));
        else if (a == "--images" && i + 1 < argc) images = std::atoi(argv[++i]);
        else if (a == "--pure") pure = true;
        else if (a == "--patch" && i + 1 < argc) patch_file = argv[++i];
        else if (a == "--fix" && i + 1 < argc) fix_file = argv[++i];
        else if (a == "--rank-order") rank_order = true;
        else if (a == "--camera" && i + 1 < argc) one = argv[++i];
        else if (name.empty() && a[0] != '-') name = a;
        else name = "?";
    }
    if (name.empty() || name == "?") {
        std::fprintf(stderr, "usage: depthcheck TRACK [--data DIR] [--out DIR] [--step UNITS] [--images N] [--camera x,y,z,yaw,pitch,roll]\n");
        return 2;
    }
    const auto game = find_game_dir(data);
    const auto file = game ? resolve_game_file(*game, "GFX/" + name + "H.DAT") : std::nullopt;
    auto track = file ? load_track(*file, name) : std::nullopt;
    if (!track) {
        std::fprintf(stderr, "depthcheck: cannot read %s\n", name.c_str());
        return 1;
    }
    std::error_code ec;
    fs::create_directories(out, ec);
    {
        TrackEdits edits;
        edits.track = name + "H";
        edits.placements = track->placements.size();
        const auto welds = track->welds;
        if (!fix_file.empty()) {
            edits = wall_cuts(*track, name + "H");
            std::ofstream(fix_file, std::ios::binary) << edits.serialize();
            std::printf("%zu corners of cliff walls moved\n", edits.corners.size());
        } else if (!patch_file.empty()) {
            std::string error;
            if (!edits.load(patch_file, &error)) {
                std::fprintf(stderr, "depthcheck: %s: %s\n", patch_file.c_str(), error.c_str());
                return 1;
            }
        }
        if (!fix_file.empty() || !patch_file.empty()) {
            apply_track_edits(*track, welds, edits, true);
            pure = true;
        }
    }

    // the cameras: along the road, both ways, in the middle and near either edge, at a bumper's
    // and the chase camera's height, and sideways from the middle
    std::vector<Camera> cams;
    const auto add = [&](float x, float y, float z, float yaw) {
        Camera c;
        c.x = x;
        c.y = y;
        c.z = z;
        c.yaw = std::fmod(yaw + 4096.0f, 2048.0f);
        c.center_y = 100.0f;
        c.focal = 128.0f;
        cams.push_back(c);
    };
    size_t spots = 0;
    if (!one.empty()) {
        Camera c;
        std::sscanf(one.c_str(), "%f,%f,%f,%f,%f,%f", &c.x, &c.y, &c.z, &c.yaw, &c.pitch, &c.roll);
        c.center_y = 100.0f;
        cams.push_back(c);
    } else {
        std::vector<std::pair<int, int>> taken;
        for (const TrackSection& s : track->sections) {
            const bool near_one = std::any_of(taken.begin(), taken.end(), [&](const auto& p) {
                return std::hypot(double(p.first - s.x), double(p.second - s.z)) < step;
            });
            if (near_one) continue;
            taken.push_back({s.x, s.z});
            const float lx = float(s.left_x - s.x), lz = float(s.left_z - s.z);
            const float yaw = std::atan2(lz, lx) * 2048.0f / 6.28318530718f;
            // every level of road there
            float below = 1e9f;
            for (int level = 0; level < 3; ++level) {
                const auto g = ground_height(*track, float(s.x), float(s.z), below);
                if (!g) break;
                ++spots;
                for (const float across : {0.0f, 0.7f, -0.7f}) {
                    const float ox = float(s.x) + lx * across, oz = float(s.z) + lz * across;
                    for (const float up : {200.0f, 500.0f})
                        for (const float turn : {0.0f, 1024.0f}) add(ox, *g + up, oz, yaw + turn);
                }
                for (const float turn : {256.0f, 512.0f, 768.0f, 1280.0f, 1536.0f, 1792.0f}) add(float(s.x), *g + 500.0f, float(s.z), yaw + turn);
                below = *g - 1500.0f;
            }
        }
    }

    const unsigned threads = std::max(1u, std::thread::hardware_concurrency());
    std::vector<std::map<Key, Stat>> stats;
    std::vector<Totals> totals;
    std::vector<int> found(cams.size()), order_found(cams.size());
    const Uint64 t0 = SDL_GetTicks();
    const auto work_out = [&] {
        std::atomic<size_t> next{0};
        stats.assign(threads, {});
        totals.assign(threads, {});
        std::vector<std::thread> pool;
        for (unsigned k = 0; k < threads; ++k)
            pool.emplace_back([&, k] {
                Worker w(*track);
                w.pure = pure;
                for (size_t i; (i = next++) < cams.size();) {
                    w.draw(cams[i]);
                    found[i] = examine(w, cams[i], int(i), stats[k], totals[k], order_found[i]);
                }
            });
        for (auto& t : pool) t.join();
    };
    work_out();
    std::map<Key, Stat> all;
    Totals tot;
    for (unsigned k = 0; k < threads; ++k) {
        for (const auto& [key, s] : stats[k]) {
            Stat& d = all[key];
            d.pixels += s.pixels;
            d.cameras += s.cameras;
            d.gap += s.gap;
            d.max_gap = std::max(d.max_gap, s.max_gap);
            if (s.worst > d.worst || (s.worst == d.worst && s.worst_cam < d.worst_cam)) {
                d.worst = s.worst;
                d.worst_cam = s.worst_cam;
            }
        }
        tot.pixels += totals[k].pixels;
        for (const auto& [key, f] : totals[k].faces) {
            tot.faces[key].pixels += f.pixels;
            tot.faces[key].views += f.views;
        }
        for (int a = 0; a < 7; ++a)
            for (int b = 0; b < 3; ++b) tot.by[a][b] += totals[k].by[a][b];
    }

    std::printf("%s: %zu places, %zu views, %.1f s\n", name.c_str(), spots, cams.size(), double(SDL_GetTicks() - t0) / 1000.0);
    std::printf("%-14s %10s %10s %10s   (ppm of all pixels)\n", "", kVerdictName[0], kVerdictName[1], kVerdictName[2]);
    const double ppm = 1e6 / double(std::max<int64_t>(1, tot.pixels));
    int64_t pairs[7]{};
    for (const auto& kv : all) ++pairs[kv.first.trick];
    for (int a = 0; a < 7; ++a)
        std::printf("%-14s %10.1f %10.1f %10.1f   %lld pairs of parts\n", kTrickName[a], double(tot.by[a][0]) * ppm, double(tot.by[a][1]) * ppm,
                    double(tot.by[a][2]) * ppm, static_cast<long long>(pairs[a]));
{
        // the faces in the way, and how many of them make up how much of it
        std::vector<std::pair<FaceKey, FaceStat>> faces(tot.faces.begin(), tot.faces.end());
        std::sort(faces.begin(), faces.end(), [](const auto& x, const auto& y) { return x.second.pixels > y.second.pixels; });
        int64_t sum = 0, run = 0;
        for (const auto& f : faces) sum += f.second.pixels;
        size_t at[3]{};
        std::ofstream list(fs::path(out) / (name + "_faces.csv"));
        list << "placement,object,part,slot,class,face,pixels,views,cumulative\n";
        for (size_t i = 0; i < faces.size(); ++i) {
            run += faces[i].second.pixels;
            const double share = double(run) / double(std::max<int64_t>(1, sum));
            if (!at[0] && share >= 0.9) at[0] = i + 1;
            if (!at[1] && share >= 0.99) at[1] = i + 1;
            if (!at[2] && share >= 0.999) at[2] = i + 1;
            const auto& [pl, part, face] = faces[i].first;
            list << side(*track, pl, part) << ',' << face << ',' << faces[i].second.pixels << ',' << faces[i].second.views << ',' << share << '\n';
        }
        std::printf("faces in the way: %zu (90%% of the pixels: %zu, 99%%: %zu, 99.9%%: %zu)\n", faces.size(), at[0], at[1], at[2]);
    }

    std::vector<std::pair<Key, Stat>> rows(all.begin(), all.end());
    std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.second.pixels > b.second.pixels; });
    std::ofstream csv(fs::path(out) / (name + ".csv"));
    csv << "trick,verdict,pixels,views,mean_gap,max_gap,worst_pixels,shown_placement,shown_object,shown_part,shown_slot,shown_class,hidden_placement,"
           "hidden_object,hidden_part,hidden_slot,hidden_class,worst_camera\n";
    for (const auto& [k, s] : rows) {
        const Camera& c = cams[size_t(std::max(0, s.worst_cam))];
        char cam[96];
        std::snprintf(cam, sizeof cam, "\"%.0f,%.0f,%.0f,%.0f,%.0f,%.0f\"", c.x, c.y, c.z, c.yaw, c.pitch, c.roll);
        csv << kTrickName[k.trick] << ',' << kVerdictName[k.verdict] << ',' << s.pixels << ',' << s.cameras << ',' << int(s.gap / double(s.pixels)) << ','
            << int(s.max_gap) << ',' << s.worst << ',' << side(*track, k.pa, k.qa) << ',' << side(*track, k.pb, k.qb) << ',' << cam << '\n';
    }
    // the worst views, not more than one from a place
    if (rank_order) found = order_found;
    std::vector<size_t> order(cams.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return found[a] > found[b]; });
    Worker w(*track);
    w.pure = pure;
    std::vector<size_t> chosen;
    for (const size_t i : order) {
        if (int(chosen.size()) >= images || found[i] == 0) break;
        if (std::any_of(chosen.begin(), chosen.end(), [&](size_t c) { return std::hypot(cams[c].x - cams[i].x, cams[c].z - cams[i].z) < 12000.0f; })) continue;
        chosen.push_back(i);
        w.draw(cams[i]);
        std::map<Key, Stat> ignored;
        Totals ignored_totals;
        int ignored_count = 0;
        examine(w, cams[i], int(i), ignored, ignored_totals, ignored_count);
        const std::string png = name + "_" + std::to_string(chosen.size()) + ".png";
        save_view(w, fs::path(out) / png);
        const Camera& c = cams[i];
        std::printf("%s  %d pixels  --camera %.0f,%.0f,%.0f,%.0f,%.0f,%.0f\n", png.c_str(), found[i], c.x, c.y, c.z, c.yaw, c.pitch, c.roll);
    }
    return 0;
}
