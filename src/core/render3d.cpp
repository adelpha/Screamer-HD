#include "core/render3d.h"

#include "core/profiler.h"
#include "core/texture_pack.h"
#include "core/track_mesh.h"

#include "core/mipmaps.h"
#include "core/worker_pool.h"

#include <algorithm>
#include <cmath>
#include <emmintrin.h>
#include <cstring>
#include <map>
#ifdef _MSC_VER
#include <intrin.h>
#endif

namespace scr {
namespace {

constexpr float kEdgeSlack = 0.35f;  // pixels at 320x200, scaled with the height

constexpr float kAngle = 6.28318530718f / 2048.0f;
constexpr float kNear = 16.0f;

using Mode = detail::FillMode;

Mode material_mode(const Material* m) {
    if (!m) return Mode::Flat;
    switch (m->type >> 1) {
    case 4: return Mode::Flat;                       // 8, 9
    case 6: return Mode::Darken;                     // 12, 13
    case 7: return Mode::Translucent;                // 14, 15
    default: return m->type >= 3 && m->type <= 7 ? Mode::Transparent : Mode::Textured;
    }
}

// Rotation for an object (or part) placement: yaw about y, then pitch about x, then roll
// about z (R = Ry * Rx * Rz).
Mat3 rotation(float ax, float ay, float az) {
    const float cy = std::cos(ay * kAngle), sy = std::sin(ay * kAngle);
    const float cx = std::cos(ax * kAngle), sx = std::sin(ax * kAngle);
    const float cz = std::cos(az * kAngle), sz = std::sin(az * kAngle);
    Mat3 r{};
    r.m[0][0] = cy * cz + sy * sx * sz;  r.m[0][1] = -cy * sz + sy * sx * cz; r.m[0][2] = sy * cx;
    r.m[1][0] = cx * sz;                 r.m[1][1] = cx * cz;                 r.m[1][2] = -sx;
    r.m[2][0] = -sy * cz + cy * sx * sz; r.m[2][1] = sy * sz + cy * sx * cz;  r.m[2][2] = cy * cx;
    return r;
}

Mat3 multiply(const Mat3& a, const Mat3& b) {
    Mat3 r{};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            r.m[i][j] = a.m[i][0] * b.m[0][j] + a.m[i][1] * b.m[1][j] + a.m[i][2] * b.m[2][j];
    return r;
}

void apply(const Mat3& r, float x, float y, float z, float& ox, float& oy, float& oz) {
    ox = r.m[0][0] * x + r.m[0][1] * y + r.m[0][2] * z;
    oy = r.m[1][0] * x + r.m[1][1] * y + r.m[1][2] * z;
    oz = r.m[2][0] * x + r.m[2][1] * y + r.m[2][2] * z;
}

} // namespace

Renderer::Renderer() = default;
Renderer::~Renderer() = default;
Renderer::Renderer(Renderer&&) noexcept = default;
Renderer& Renderer::operator=(Renderer&&) noexcept = default;

void Renderer::set_threads(int threads) {
    pool_ = std::make_unique<WorkerPool>(threads);
}

namespace {
bool cpu_has_avx2() {
#ifdef _MSC_VER
    int r[4];
    __cpuid(r, 0);
    if (r[0] < 7) return false;
    __cpuid(r, 1);
    // OSXSAVE and AVX, and the system keeps the YMM registers
    if ((r[2] & 0x18000000) != 0x18000000 || (_xgetbv(0) & 6) != 6) return false;
    __cpuidex(r, 7, 0);
    return (r[1] & (1 << 5)) != 0;
#else
    return __builtin_cpu_supports("avx2");
#endif
}
} // namespace

bool Renderer::set_fill_path(FillPath path) {
    static const bool avx2 = cpu_has_avx2();
    if (path == FillPath::Avx2 && !avx2) return false;
    fill_rows_ = path == FillPath::Sse2 || !avx2 ? detail::fill_rows_sse2 : detail::fill_rows_avx2;
    return true;
}

const char* Renderer::fill_path_name() const {
    return fill_rows_ == detail::fill_rows_sse2 ? "sse2" : fill_rows_ == detail::fill_rows_avx2 ? "avx2" : "auto";
}

namespace detail {
uint8_t library_texel(const MaterialLibrary* lib, const Material* mat, int u, int v, int frame) {
    return lib->texel(*mat, u, v, frame);
}

void tri_edge_slack(const Tri& t, float slack, float area, float out[3]) {
    const float s = -slack / std::fabs(area);
    out[0] = t.sealed & 1 ? s * std::hypot(t.c.x - t.b.x, t.c.y - t.b.y) : 0.0f;
    out[1] = t.sealed & 2 ? s * std::hypot(t.a.x - t.c.x, t.a.y - t.c.y) : 0.0f;
    out[2] = t.sealed & 4 ? s * std::hypot(t.b.x - t.a.x, t.b.y - t.a.y) : 0.0f;
}
} // namespace detail
void Renderer::sky_rows(int y0, int y1) {
    // (after the solid polygons: the sky only where none of them is)
    Framebuffer& fb = *fb_;
    const int w = fb.width();
    if (!bg_columns_.empty()) {
        draw_background_rows(*track_->background, *cam_, fb, y0, y1, bg_columns_.data(), sky_tilt_, depth_.data());
        return;
    }
    for (int y = y0; y < y1; ++y) {
        const float* const drow = depth_.data() + size_t(y) * size_t(w);
        uint8_t* const dst = &fb.at(0, y);
        for (int x = 0; x < w; ++x)
            if (drow[x] == 0.0f) dst[x] = sky_;
    }
}

void Renderer::clear_rows(int y0, int y1) {
    Framebuffer& fb = *fb_;
    const int w = fb.width();
    std::fill(depth_.begin() + ptrdiff_t(y0) * w, depth_.begin() + ptrdiff_t(y1) * w, 0.0f);
    if (!bg_columns_.empty()) draw_background_rows(*track_->background, *cam_, fb, y0, y1, bg_columns_.data(), sky_tilt_, nullptr);
    else std::fill(&fb.at(0, y0), &fb.at(0, y0) + size_t(y1 - y0) * size_t(w), sky_);
}

void Renderer::begin(const Track& track, const Camera& cam, Framebuffer& fb, uint8_t sky, bool clear_at_finish) {
    if (skip_) return;
    track_ = &track;
    cam_ = &cam;
    fb_ = &fb;
    sky_ = sky;
    clear_at_finish_ = clear_at_finish;
    geo_.clear();
    model_jobs_.clear();
    placements_pending_ = false;
    geometry_done_ = false;
    job_count_ = 0;
    if (car_depth_ && track.materials && (linings_of_ != &track || linings_.size() != track.materials->materials().size())) {
        linings_of_ = &track;
        linings_.clear();
        for (const Material& m : track.materials->materials()) linings_.push_back(car_lining(m) ? 1 : 0);
    }
    if (!pool_) pool_ = std::make_unique<WorkerPool>();
    if (!sink_) depth_.resize(size_t(fb.width()) * size_t(fb.height()));
    const int w = fb.width(), h = fb.height();
    // (the background covers every pixel when there is one; the sky colour otherwise)
    bg_columns_.clear();
    if (track.background && !sink_) background_columns(*track.background, cam, fb, bg_columns_);
    if (!clear_at_finish && !sink_) {
        const int bands = std::max(1, std::min(h, pool_->threads() * 2));
        pool_->run(bands, [&](int b) { clear_rows(h * b / bands, h * (b + 1) / bands); });
    }

    // World -> camera with the rotation built by matrix_from_angles (camera_build_matrices):
    // a0 = pitch, a1 = yaw, a2 = roll. Matched against the original's screen for the same
    // camera (g_camera) in frozen frames of the original: camera space c = M * (v - eye), the
    // camera looks down -z, camera +x is screen left, and the projection centre sits at
    // (w / 2, center_y).
    const float s0 = std::sin(cam.pitch * kAngle), c0 = std::cos(cam.pitch * kAngle);
    const float s1 = std::sin(cam.yaw * kAngle), c1 = std::cos(cam.yaw * kAngle);
    const float s2 = std::sin(cam.roll * kAngle), c2 = std::cos(cam.roll * kAngle);
    const float t = s1 * s0, u = c1 * s0;
    view_.m[0][0] = c2 * c1 - t * s2;    view_.m[0][1] = s2 * c0; view_.m[0][2] = u * s2 + s1 * c2;
    view_.m[1][0] = -(c2 * t + c1 * s2); view_.m[1][1] = c2 * c0; view_.m[1][2] = u * c2 - s1 * s2;
    view_.m[2][0] = -(c0 * s1);          view_.m[2][1] = -s0;     view_.m[2][2] = c1 * c0;

    // The sides of the view. A point projects to sx = cx - x f / d, sy = cy - y f / d with
    // d = 128 - z, so it is on screen where x f <= cx d, -x f <= (w - cx) d, y f <= cy d and
    // -y f <= (h - cy) d: four planes through (0, 0, 128).
    const float scale = float(h) / 200.0f;
    const float f = cam.focal * scale;
    const float fx = cam.focal * fb.unit_x();  // (across: square pixels on a wide picture)
    const float cx = float(w) * 0.5f + cam.shift_x * fb.unit_x(), cy = cam.center_y * scale;
    plane_count_ = 0;
    auto plane = [&](float nx, float ny, float k) {
        // nx x + ny y - k (128 - z) <= 0 inside
        if (k <= 0) return;
        const float len = std::sqrt(nx * nx + ny * ny + k * k);
        planes_[size_t(plane_count_++)] = {nx / len, ny / len, k / len, -128.0f * k / len};
    };
    plane(fx, 0, cx);
    plane(-fx, 0, float(w) - cx);
    plane(0, f, cy);
    plane(0, -f, float(h) - cy);
    // the view-distance fade (d = 128 - z = 128 + depth)
    fade_ = cam.far_depth < 1e29f;
    if (fade_) {
        const float start = std::min(cam.fade_depth, cam.far_depth);
        fade_iz_ = 1.0f / (128.0f + start);
        fade_start_ = start;
        fade_range_ = std::max(1.0f, cam.far_depth - start);
    }
}

bool Renderer::sphere_visible(float x, float y, float z, float r) const {
    if (z - r > -kNear) return false;  // wholly in front of the near plane
    if (-z - r > cam_->far_depth) return false;  // wholly beyond the far clip (view distance)
    for (int i = 0; i < plane_count_; ++i) {
        const auto& p = planes_[size_t(i)];
        if (p[0] * x + p[1] * y + p[2] * z + p[3] > r) return false;
    }
    return true;
}

SceneFrame Renderer::scene_frame() const {
    SceneFrame f{};
    f.track = track_;
    f.cam = cam_;
    f.width = fb_->width();
    f.height = fb_->height();
    f.wide = fb_->wide;
    f.unit_x = fb_->unit_x();
    f.sky = sky_;
    f.sky_tilt = sky_tilt_;
    f.fade = fade_;
    f.fade_iz = fade_iz_;
    f.fade_start = fade_start_;
    f.fade_range = fade_range_;
    f.mipmaps = mipmaps_;
    f.mip_sharpness = mip_sharpness_;
    f.car_slack = car_slack_;
    f.car_cover = car_cover_;
    f.backdrop = backdrop_;
    f.mesh = use_mesh_ ? mesh_.get() : nullptr;
    f.mesh_ranges = &mesh_ranges_;
    f.mesh_panes = &mesh_panes_;
    f.anim_counter = anim_counter_;
    return f;
}

bool Renderer::draw_mesh(const Track& track, const Camera& cam, Framebuffer& fb) {
    begin(track, cam, fb, 0, true);
    find_mesh();
    if (!use_mesh_) return false;
    mesh_visible();
    SceneFrame f = scene_frame();
    sink_->draw_scene(f);
    return true;
}

bool Renderer::draw_cube(const Track& track, float x, float y, float z, float far_depth, Framebuffer& fb) {
    std::array<Camera, 6> cams;
    for (int i = 0; i < 6; ++i) cams[size_t(i)] = cube_face_camera(x, y, z, i, far_depth);
    begin(track, cams[0], fb, 0, true);
    find_mesh();
    if (!use_mesh_) return false;
    // (every way: whatever is near enough; no panes of glass)
    mesh_ranges_.clear();
    mesh_panes_.clear();
    const auto& all = track.placements;
    for (size_t i = 0; i < all.size() && i < mesh_->ranges.size(); ++i) {
        const TrackMesh::Range& r = mesh_->ranges[i];
        if (!r.count) continue;
        const int instead = pure_depth_ && i < track.depth_object.size() ? track.depth_object[i] : -1;
        const Model& m = instead >= 0 ? track.depth_objects[size_t(instead)] : track.objects[size_t(all[i].object)];
        const float reach = far_depth * 1.7320508f + std::max(0.0f, m.radius);
        const float dx = float(all[i].x) - x, dy = float(all[i].y) - y, dz = float(all[i].z) - z;
        if (m.radius >= 0 && dx * dx + dy * dy + dz * dz > reach * reach) continue;
        if (!mesh_ranges_.empty() && int(r.first) - (mesh_ranges_.back()[0] + mesh_ranges_.back()[1]) <= 512) mesh_ranges_.back()[1] = int(r.first + r.count) - mesh_ranges_.back()[0];
        else mesh_ranges_.push_back({int(r.first), int(r.count)});
    }
    if (mesh_->rig.count) mesh_ranges_.push_back({int(mesh_->rig.first), int(mesh_->rig.count)});  // (the floodlights' rig)
    return sink_->draw_cube(scene_frame(), cams.data());
}

RenderStats Renderer::draw_track(const Track& track, const Camera& cam, Framebuffer& fb, uint8_t sky) {
    begin(track, cam, fb, sky, true);
    draw_placements();
    return finish();
}

void Renderer::draw_placements() {
    if (skip_) return;
    placements_pending_ = true;
    placements_at_ = model_jobs_.size();
}

void Renderer::draw_model(const Model& model, const Pose& pose, const std::vector<bool>* part_mask) {
    if (skip_ || (pose.lights_only && !headlights_on_)) return;
    if ((pose.shadow_only || pose.lights_only) && !(sink_ && sink_->takes_objects() && static_mesh_ && !lod_ && !trace_)) return;
    model_jobs_.push_back({&model, pose, part_mask});
}

void Renderer::copy_draws(Renderer& to) const {
    for (size_t k = 0; k <= model_jobs_.size(); ++k) {
        if (placements_pending_ && k == placements_at_) to.draw_placements();
        if (k == model_jobs_.size()) break;
        const ModelJob& m = model_jobs_[k];
        if (m.pose.lights_only) continue;
        Pose pose = m.pose;
        pose.env = nullptr;
        pose.shadow_only = false;
        to.draw_model(*m.model, pose, m.part_mask);
    }
}

// The mesh of the track as it is drawn now (made again when that changes).
void Renderer::find_mesh() {
    use_mesh_ = static_mesh_ && sink_ && sink_->takes_mesh() && !lod_ && !trace_ && track_;
    if (!use_mesh_) return;
    const std::array<bool, 7> o{pure_depth_, seal_all_edges_, weld_joints_, folded_faces_, face_lists_, textures_, clamp_edges_};
    if (mesh_ && mesh_of_ == track_ && mesh_version_ == track_->geometry_version && mesh_options_ == o && mesh_floods_ == floods_version_) return;
    const prof::Zone zone("track mesh");
    mesh_ = std::make_shared<TrackMesh>();
    build_track_mesh(*track_, {pure_depth_, seal_all_edges_, weld_joints_, folded_faces_, face_lists_, textures_, clamp_edges_}, *mesh_);
    const int own = track_->materials ? int(track_->materials->materials().size()) : 0;
    add_flood_rig(floods_, *mesh_, track_->materials ? FloodPicture{flood_w_, flood_h_, own, own + 1} : FloodPicture{});
    mesh_floods_ = floods_version_;
    mesh_of_ = track_;
    mesh_version_ = track_->geometry_version;
    mesh_options_ = o;
}

// The panes of glass of a placement in view, and all of those far to near (as finish() sorts what the CPU
// draws): what one reflects is under the next one's tint.
void Renderer::add_panes(uint32_t first, uint32_t count) {
    for (uint32_t t = first; t < first + count; ++t) {
        const float* v = mesh_->panes.data() + size_t(t) * size_t(TrackMesh::kTriTexels) * 4;
        const float* o = mesh_->parts.data() + size_t(v[19]) * size_t(TrackMesh::kPartTexels) * 4;
        const float x = o[0] + (v[0] + v[4] + v[8]) / 3 - cam_->x, y = o[1] + (v[1] + v[5] + v[9]) / 3 - cam_->y, z = o[2] + (v[2] + v[6] + v[10]) / 3 - cam_->z;
        pane_order_.push_back({x * x + y * y + z * z, int(t)});
    }
}
void Renderer::sort_panes() {
    std::stable_sort(pane_order_.begin(), pane_order_.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    mesh_panes_.clear();
    for (const auto& p : pane_order_) mesh_panes_.push_back(p.second);
}

// The parts of it that may be in view.
void Renderer::mesh_visible() {
    mesh_ranges_.clear();
    pane_order_.clear();
    const auto& all = track_->placements;
    for (size_t i = 0; i < all.size() && i < mesh_->ranges.size(); ++i) {
        const TrackMesh::Range& r = mesh_->ranges[i];
        const TrackMesh::Range& panes = mesh_->pane_ranges[i];
        if (!r.count && !panes.count) continue;
        const Placement& p = all[i];
        const float dx = float(p.x) - cam_->x, dz = float(p.z) - cam_->z;
        if (std::fabs(dx) > cam_->far_distance || std::fabs(dz) > cam_->far_distance) continue;
        const int instead = pure_depth_ && i < track_->depth_object.size() ? track_->depth_object[i] : -1;
        const Model& m = instead >= 0 ? track_->depth_objects[size_t(instead)] : track_->objects[size_t(p.object)];
        if (m.radius >= 0) {
            float cx, cy, cz;
            apply(view_, dx, float(p.y) - cam_->y, dz, cx, cy, cz);
            if (!sphere_visible(cx, cy, cz, m.radius)) continue;
        }
        add_panes(panes.first, panes.count);
        if (!r.count) continue;
        // (a few triangles out of view in between cost less than another range)
        if (!mesh_ranges_.empty() && int(r.first) - (mesh_ranges_.back()[0] + mesh_ranges_.back()[1]) <= 256) mesh_ranges_.back()[1] = int(r.first + r.count) - mesh_ranges_.back()[0];
        else mesh_ranges_.push_back({int(r.first), int(r.count)});
    }
    sort_panes();
    if (mesh_->rig.count) mesh_ranges_.push_back({int(mesh_->rig.first), int(mesh_->rig.count)});  // (the floodlights' rig)
}

Pose Renderer::placement_pose(size_t i, const Model*& model) const {
    const Placement& p = track_->placements[i];
    const int instead = pure_depth_ && i < track_->depth_object.size() ? track_->depth_object[i] : -1;
    const Model& m = instead >= 0 ? track_->depth_objects[size_t(instead)] : track_->objects[size_t(p.object)];
    Pose pose{float(p.x), float(p.y), float(p.z), float(p.ax), float(p.ay), float(p.az), p.animation, p.reflection};
    // The original draws whole objects far to near (cell by cell) without a depth
    // buffer, and the track relies on the order: flat ground quads beside the road are
    // drawn before the road and its verges, which cover them where the quad pokes
    // through. (Only ground below the eye: flat ceilings overhead keep their depth.)
    if (!pure_depth_ && p.slot != 0 && m.flat && float(p.y + m.flat_y) < cam_->y) pose.depth_bias = -kFlatGroundBias;
    if (pure_depth_ && ground_sheet(*track_, p) && float(p.y + track_->objects[size_t(p.object)].flat_y) < cam_->y) pose.depth_bias = -kPureFlatGroundBias;
    // The objects the original itself draws early (vis_sort_cells: as if so much further
    // away), the ground sheets and the cliff faces under a road: what lies up to that far
    // behind them is drawn over them. A cliff's top edge stands above the road it carries
    // and is only hidden by the road, the verge and the hills beyond being painted on top.
    static constexpr float kClassBias[5] = {0.0f, 6000.0f, 3200.0f, 24000.0f, 800.0f};

    if (!pure_depth_ && m.draw_class >= 1 && m.draw_class <= 4) pose.depth_bias = std::min(pose.depth_bias, -kClassBias[m.draw_class]);
    // (road pieces; some stretches of road are listed with the scenery)
    pose.seal_edges = p.slot == 0 || (m.has_strips && !seal_all_edges_);
    if ((weld_joints_ || instead >= 0) && i < track_->welds.size() && !track_->welds[i].empty()) pose.shifts = &track_->welds[i];
    model = &m;
    return pose;
}

// (use_mesh_) What of the track is not in its mesh: animated parts as objects, the rest left to the CPU.
void Renderer::add_animated_placements() {
    left_.clear();
    const bool objects = sink_ && sink_->takes_objects();
    const float reach = std::max(45000.0f, cam_->far_distance);  // (the reflections look all round)
    for (const uint32_t i : mesh_->left_list) {
        ModelJob job{};
        const Placement& p = track_->placements[i];
        job.pose = placement_pose(i, job.model);
        if (!objects) {
            left_.push_back({i, false});
            continue;
        }
        job.pose.seal_edges = false;  // (the road's; its moving parts meet nothing edge to edge)
        job.pose.shifts = nullptr;  // (the welds move still parts)
        if (std::fabs(float(p.x) - cam_->x) > reach || std::fabs(float(p.z) - cam_->z) > reach) continue;
        if (!add_object(job, true)) left_.push_back({i, job.object});
    }
}

void Renderer::draw_placement_range(Geo& g, size_t i0, size_t i1) {
    const auto& all = track_->placements;
    g.meshed = use_mesh_;
    for (size_t n = i0; n < i1; ++n) {
        const size_t i = use_mesh_ ? left_[n].placement : n;
        const Placement& p = all[i];
        const float dx = float(p.x) - cam_->x, dz = float(p.z) - cam_->z;
        if (std::fabs(dx) > cam_->far_distance || std::fabs(dz) > cam_->far_distance) continue;
        const Model* m = nullptr;
        const Pose pose = placement_pose(i, m);
        g.animated = use_mesh_ && left_[n].animated;
        g.source.placement = int32_t(i);
        draw_model_into(g, *m, pose, nullptr);
        g.source.placement = -1;
    }
    g.meshed = g.animated = false;
}

void Renderer::flush_geometry() {
    if (skip_ || geometry_done_) return;
    geometry_done_ = true;
    // Everything drawn since begin(), on all threads: the track's placements a few at a time
    // and each model, every job into lists of its own. The lists are then used in the order
    // of the draw calls, so the result is the same as drawing one thing after another.
    constexpr size_t kPlacementsPerJob = 8;
    if (placements_pending_) find_mesh();
    else use_mesh_ = false;
    if (use_mesh_) {
        const prof::Zone z("mesh in view");
        mesh_visible();
    }
    // the models the sink draws from meshes: nothing of them to work out here
    objects_.clear();
    object_parts_.clear();
    headlights_.clear();
    {
        const std::array<bool, 4> options{folded_faces_, face_lists_, textures_, clamp_edges_};
        if (object_meshes_of_ != track_ || object_meshes_version_ != track_->geometry_version || object_options_ != options || object_meshes_.size() > 64 || animated_meshes_.size() > 256) {
            object_meshes_.clear();
            animated_meshes_.clear();
            headlight_models_.clear();
            object_meshes_of_ = track_;
            object_meshes_version_ = track_->geometry_version;
            object_options_ = options;
        }
    }
    if (use_mesh_) add_animated_placements();
    const size_t placements = !placements_pending_ ? 0 : use_mesh_ ? left_.size() : track_->placements.size();
    const size_t chunks = (placements + kPlacementsPerJob - 1) / kPlacementsPerJob;
    {
        const bool objects = sink_ && sink_->takes_objects();
        size_t kept = 0, at = placements_at_;
        for (size_t k = 0; k < model_jobs_.size(); ++k) {
            ModelJob& m = model_jobs_[k];
            m.env = env_scroll(m.pose);
            if (objects && add_object(m)) {
                if (k < placements_at_) --at;
                continue;
            }
            if (kept != k) model_jobs_[kept] = m;
            ++kept;
        }
        model_jobs_.resize(kept, ModelJob{});
        if (placements_pending_) placements_at_ = at;
    }
    const size_t models = model_jobs_.size();
    job_count_ = chunks + models;
    if (job_geo_.size() < job_count_) job_geo_.resize(job_count_);
    // job order: the models drawn before draw_placements(), the placements, the other models
    const size_t before = placements_pending_ ? placements_at_ : models;
    const prof::Zone zone("geometry");
    const auto run_job = [&](int job) {
        const prof::Zone job_zone("geometry job");
        Geo& g = job_geo_[size_t(job)];
        g.clear();
        const size_t k = size_t(job);
        if (k >= before && k < before + chunks) {
            const size_t c = k - before;
            draw_placement_range(g, c * kPlacementsPerJob, std::min(placements, (c + 1) * kPlacementsPerJob));
        } else {
            const ModelJob& m = model_jobs_[k < before ? k : k - chunks];
            g.object = m.object;
            g.env = m.env;
            draw_model_into(g, *m.model, m.pose, m.part_mask);
        }
    };
    // (with the track and the cars on the graphics card there is too little left to wake the threads for)
    if (use_mesh_ && job_count_ <= 24) {
        for (int job = 0; job < int(job_count_); ++job) run_job(job);
    } else {
        pool_->run(int(job_count_), run_job);
    }
    // the translucent polygons and the counts of all jobs together
    Geo& all = geo_;
    for (size_t k = 0; k < job_count_; ++k) {
        const Geo& o = job_geo_[k];
        const uint32_t vert0 = uint32_t(all.deferred_verts.size());
        for (Deferred d : o.deferred) {
            d.first += vert0;
            all.deferred.push_back(d);
        }
        all.deferred_verts.insert(all.deferred_verts.end(), o.deferred_verts.begin(), o.deferred_verts.end());
        all.stats.objects += o.stats.objects;
        all.stats.faces += o.stats.faces;
    }
    model_jobs_.clear();
    placements_pending_ = false;
}

void Renderer::Geo::clear() {
    deferred.clear();
    deferred_verts.clear();
    fills.clear();
    tris.clear();
    tri_normals.clear();
    tri_rows.clear();
    sources.clear();
    source = {};
    stats = {};
    edge_slack = 0;
    painter = false;
    car = 0;
    paint = false;
    bias_test_only = false;
    meshed = false;
    object = false;
    animated = false;
    env = {};
    car_by_depth = false;
}

// A material that is all black (every texel of its first frame, or its flat colour).
bool Renderer::car_lining(const Material& m) const {
    const auto dark = [&](uint8_t c) {
        const Rgb& p = track_->palette[c];
        return int(p.r) + p.g + p.b <= 60;
    };
    if (!track_->materials || m.width <= 0 || m.height <= 0) return dark(m.color);
    if (!dark(m.color)) return false;
    int bright = 0;
    for (int v = 0; v < m.height; ++v)
        for (int u = 0; u < m.width; ++u) bright += dark(track_->materials->texel(m, u, v, 0)) ? 0 : 1;
    return bright * 10 < m.width * m.height;
}

std::array<int, 2> Renderer::env_scroll(const Pose& pose) const {
    // The glass scroll: movement since the last frame, in camera space, times the rate;
    // rounded to nearest (FIST) and wrapped to the 256-texel reflection map.
    int env_off_x = 0, env_off_z = 0;
    if (pose.env) {
        EnvScroll& e = *pose.env;
        const int px = int(pose.x), py = int(pose.y), pz = int(pose.z);
        if (!e.started) {
            e.prev[0] = px; e.prev[1] = py; e.prev[2] = pz;
            e.started = true;
        }
        float cx, cy, cz;
        apply(view_, float(px - e.prev[0]), float(py - e.prev[1]), float(pz - e.prev[2]), cx, cy, cz);
        e.acc[0] = cx * pose.env_rate + e.acc[0];
        e.acc[1] = cy * pose.env_rate + e.acc[1];
        e.acc[2] = cz * pose.env_rate + e.acc[2];
        env_off_x = int(std::lrint(e.acc[0])) & 0xff;
        env_off_z = int(std::lrint(e.acc[2])) & 0xff;
        e.prev[0] = px; e.prev[1] = py; e.prev[2] = pz;
    }
    return {env_off_x, env_off_z};
}

Mat3 Renderer::pose_rotation(const Pose& pose) const {
    // The game turns objects the other way round from the camera: negate the yaw (checked
    // against the original: walls facing the road, cars seen from behind in the intro).
    Mat3 rot = rotation(pose.ax, -pose.ay, pose.az);
    if (pose.billboard) {
        // the inverse of the view rotation: the model's x/y plane ends up across the view
        // and turned half round about its y so its front faces the camera
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c) rot.m[r][c] = view_.m[c][r] * (c == 1 ? 1.0f : -1.0f);
    }
    return rot;
}

void Renderer::part_frame(const Model& model, const Pose& pose, const Mat3& rot, size_t pi, Mat3& prot, float& ox, float& oy, float& oz) const {
        const Part& full = model.parts[pi];
        // Part placement inside the object, then the object's.
        const PartPose* pp = pose.parts && pi < pose.parts->size() ? &(*pose.parts)[pi] : nullptr;
        std::array<int32_t, 3> angles = full.angles;
        std::array<int32_t, 3> offset = full.offset;
        if (pp && pp->angles) angles = {pp->ax, pp->ay, pp->az};
        if (pp && pp->y) offset[1] = pp->oy;
        const bool placed = angles != std::array<int32_t, 3>{};
        // (the yaw negated as for whole objects, so a part turns the way the game turns it)
        prot = placed ? multiply(rot, rotation(float(angles[0]), -float(angles[1]), float(angles[2]))) : rot;
        apply(rot, float(offset[0]), float(offset[1]), float(offset[2]), ox, oy, oz);
        if (!full.frames.empty()) {
            // A part of an animated object (object_load_bbox): this frame's matrix (stored by
            // columns; it also swaps y and z, which is why the game flips its back-face test
            // for these objects) and position, following the global animation counter.
            std::array<float, 12> fr{};
            const size_t n = full.frames.size();
            if (anim_phase_ < 0) {
                const auto& f = full.frames[size_t((int64_t(n) * (anim_counter_ & 0xffff)) >> 16) % n];
                for (size_t k = 0; k < 12; ++k) fr[k] = float(f[k]);
            } else {
                const float at = std::min(anim_phase_, 0.99999f) * float(n);
                const size_t f0 = size_t(at) % n;
                const auto &a = full.frames[f0], &c = full.frames[(f0 + 1) % n];
                // (a frame far from the one before, as where a cycle begins again: no in-between)
                float t = at - float(size_t(at)), turned = 0, moved = 0;
                for (size_t k = 0; k < 9; ++k) turned += std::fabs(float(c[k]) - float(a[k])) / 16384.0f;
                for (size_t k = 9; k < 12; ++k) moved += std::fabs(float(c[k]) - float(a[k]));
                if (turned > 3.0f || moved > 2000.0f) t = 0;
                for (size_t k = 0; k < 12; ++k) fr[k] = float(a[k]) + (float(c[k]) - float(a[k])) * t;
            }
            Mat3 pm{};
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 3; ++c) pm.m[r][c] = fr[size_t(c * 3 + r)] / 16384.0f;
            prot = multiply(rot, pm);
            apply(rot, fr[9], fr[10], fr[11], ox, oy, oz);
        }
        ox += pose.x - cam_->x;
        oy += pose.y - cam_->y;
        oz += pose.z - cam_->z;
}

std::array<float, 3> Renderer::ground_under(const Pose& pose, const Mat3& rot) const {
    if (rot.m[1][1] <= 0.7f) return {};
        // The plane through the car's wheels on the road, a little higher (the road rises towards the
        // nose at the foot of a hill): the bodywork that leans below it counts as on it, so that the
        // road does not hide it, as in the original, which draws a car over the road. Walls do.
        constexpr float kAbove = 40.0f;
        float px, py, pz, nx, ny, nz;
        const Mat3& r = rot;
        apply(view_, pose.x + kAbove * r.m[0][1] - cam_->x, pose.y + kAbove * r.m[1][1] - cam_->y, pose.z + kAbove * r.m[2][1] - cam_->z, px, py, pz);
        apply(view_, r.m[0][1], r.m[1][1], r.m[2][1], nx, ny, nz);
        const float k = nx * px + ny * py + nz * pz - 128.0f * nz;  // (less the eye: z = 128)
        if (k < -1.0f) {
            const float scale = float(fb_->height()) / 200.0f;
            const float f = cam_->focal * scale, fx = cam_->focal * fb_->unit_x();
            const float cx = float(fb_->width()) * 0.5f + cam_->shift_x * fb_->unit_x(), cy = cam_->center_y * scale;
            return {-nx / fx / k, -ny / f / k, (nx * cx / fx + ny * cy / f - nz) / k};
        }
    return {};
}

bool Renderer::add_object(ModelJob& job, bool animated_only) {
    const Model& model = *job.model;
    const Pose& pose = job.pose;
    if (!static_mesh_ || lod_ || trace_ || job.part_mask || pose.billboard || pose.bias_test_only || pose.seal_edges || pose.shifts) return false;
    if (pose.lights_only) {
        add_headlights(model, pose, pose_rotation(pose), size_t(1) << 20);  // (on no object that is drawn)
        return true;
    }
    // (a car in the original's order is drawn on the CPU's triangles: here only for its shadow and its reflection)
    const bool drawn = !(model.car && !car_depth_) && !pose.shadow_only;
    std::shared_ptr<ObjectMesh>& mesh = (animated_only ? animated_meshes_ : object_meshes_)[&model];
    if (!mesh || mesh->check != object_check(model)) {
        mesh = std::make_shared<ObjectMesh>();
        TrackMeshOptions o;
        o.folded = folded_faces_;
        o.face_lists = face_lists_;
        o.textures = textures_;
        o.clamp_edges = clamp_edges_;
        build_object_mesh(model, track_->materials ? &*track_->materials : nullptr, car_depth_ && linings_of_ == track_ ? &linings_ : nullptr, o, *mesh, animated_only);
    }
    job.object = drawn;
    if (!mesh->tris.empty()) {
        const Mat3 rot = pose_rotation(pose);
        SceneObject ob;
        ob.mesh = mesh.get();
        ob.first_part = uint32_t(object_parts_.size() / (size_t(SceneFrame::kObjectTexels) * 4));
        ob.car = model.car;
        ob.own = pose.paint;
        ob.shadow_only = pose.shadow_only;
        ob.sheltered = pose.reflection != 0;
        ob.at = {pose.x - cam_->x, pose.y - cam_->y, pose.z - cam_->z};
        ob.radius = model.radius;  // (the scenery's moving parts too: the static ones are in the sun's shadow map)
        ob.in_view = drawn;
        if (model.radius >= 0) {
            float cx, cy, cz;
            apply(view_, pose.x - cam_->x, pose.y - cam_->y, pose.z - cam_->z, cx, cy, cz);
            ob.in_view = drawn && sphere_visible(cx, cy, cz, model.radius);
        }
        const std::array<float, 3> ground = model.car ? ground_under(pose, rot) : std::array<float, 3>{};
        // (ours) a car's bodywork: each part a little nearer for each other part further from the eye,
        // as the original draws them far to near (by their centres) and so the nearer over the
        // further where they meet: the Bullet's body keeps an old rear panel inside its rear
        // section, its top edge a few units out through the deck
        std::vector<float> body_dist(model.parts.size(), -1.0f);
        if (model.car)
            for (size_t pi = 0; pi < model.parts.size(); ++pi) {
                const Part& part = model.parts[pi];
                if (part.wheel || !mesh->parts[pi].count) continue;
                Mat3 m{};
                float ox, oy, oz, cx, cy, cz;
                part_frame(model, pose, rot, pi, m, ox, oy, oz);
                apply(m, float(part.bound_x), float(part.bound_y), float(part.bound_z), cx, cy, cz);
                cx += ox;
                cy += oy;
                cz += oz;
                body_dist[pi] = std::sqrt(cx * cx + cy * cy + cz * cz);
            }
        for (size_t pi = 0; pi < model.parts.size(); ++pi) {
            Mat3 m{};
            float ox = 0, oy = 0, oz = 0;
            if (mesh->parts[pi].count) part_frame(model, pose, rot, pi, m, ox, oy, oz);
            const Part& part = model.parts[pi];
            const float wheel = !model.car ? kWheelBias : car_wheel_bias_;
            float bias = pose.depth_bias + (part.wheel ? wheel + (part.name.back() == 'x' ? 16.0f : 0.0f) : 0.0f);
            if (body_dist[pi] >= 0.0f)
                for (const float d : body_dist)
                    if (d > body_dist[pi]) bias += kCarPartOrderBias;
            object_parts_.insert(object_parts_.end(),
                                 {m.m[0][0], m.m[1][0], m.m[2][0], ox, m.m[0][1], m.m[1][1], m.m[2][1], oy, m.m[0][2], m.m[1][2], m.m[2][2], oz, bias, float(pose.animation),
                                  float(pose.reflection), float((pose.paint ? 1 : 0) | (pose.fade ? pose.fade->flags() : 0)), ground[0], ground[1], ground[2], float(job.env[0]), float(job.env[1]),
                                  model.car ? -car_lining_bias_ : 0.0f, 0.0f, 0.0f});
        }
        add_headlights(model, pose, rot, objects_.size());
        objects_.push_back(ob);
        ++geo_.stats.objects;
    }
    return pose.shadow_only || (drawn && !mesh->left);
}

// (ours) A car's headlights, as lights where its beams were or its lamps are.
void Renderer::add_headlights(const Model& model, const Pose& pose, const Mat3& rot, size_t object) {
    if (!model.car || !headlights_on_ || pose.headlights == Pose::Headlights::Off) return;
    const HeadlightModel& hm = headlight_model(model);
    if (hm.part < 0 || size_t(hm.part) >= model.parts.size() || (!hm.beams && pose.headlights != Pose::Headlights::On)) return;
    Mat3 m{};
    float ox, oy, oz;
    part_frame(model, pose, rot, size_t(hm.part), m, ox, oy, oz);
    for (size_t li = 0; li < hm.lights.size(); ++li) {
        const auto& l = hm.lights[li];
        const auto& lamp = hm.lamps[li];
        float px, py, pz, dx, dy, dz, qx, qy, qz;
        apply(m, lamp[0], lamp[1], lamp[2], qx, qy, qz);
        apply(m, l[0], l[1], l[2], px, py, pz);
        apply(m, l[3], l[4], l[5], dx, dy, dz);
        const float len = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (len < 1e-6f) continue;
        headlights_.insert(headlights_.end(), {px + ox, py + oy, pz + oz, dx / len, dy / len, dz / len, pose.paint ? 1.0f : 0.0f, float(object),
                                               qx + ox, qy + oy, qz + oz});
    }
}

// Where the headlights are in the cars' textures, marked by hand: the texture (ObjectTexture::key)
// and the lamp's texels in it, first and last.
struct LampTexels {
    uint64_t key;
    int u0, v0, u1, v1;
};
constexpr LampTexels kLampTexels[] = {
    // (fauto's textures have two keys: on MAP4, and on the tracks whose cars have no beams)
    // (none for AUTO00 and AUTO05: painted_lamp finds their headlights, above the lamps of the bumper)
    // AUTO01
    {0xfadd85043b53, 3, 40, 11, 49}, {0xfadd85043b53, 58, 40, 66, 49},
    // AUTO02
    {0xd4bed42dfb73, 16, 22, 32, 31}, {0xd4bed42dfb73, 63, 22, 79, 31},
    {0x805250f6ed25, 16, 22, 32, 31}, {0x805250f6ed25, 63, 22, 79, 31},
    // AUTO03
    {0xe6303c2e5acf, 4, 51, 14, 56}, {0xe6303c2e5acf, 39, 51, 49, 56},
    // AUTO04
    {0xf94c04e9d419, 2, 3, 11, 14},
    {0x157030a638e1, 2, 3, 11, 14},
    // AUTO06
    {0xc3d234f5456f, 23, 7, 34, 14},
};

// The two cars whose headlights are folded away on the tracks by day (on the night track they are up):
// a texture of the nose and where the night track has the lamp on it.
struct FoldedLamp {
    uint64_t key;
    float at[3];
};
constexpr FoldedLamp kFoldedLamps[] = {
    {0x99ddb73c2f71, {213, 170, -634}},  // AUTO00
    {0x8f45a5e3eb75, {213, 204, -586}},  // AUTO05
};

// Where a headlight is painted on a car's nose (its part with the beams; x >= 0, the other side's is
// its mirror image): the middle of what shows the texels marked in kLampTexels; for a car without
// any, the largest patch, to the side of the racing number, of paint facing forward
// that is light and nearly grey in both of the car's paint schemes (a white car's body is not light
// in its other one). The brightest paint with a patch as large as a lamp counts (the silver cars'
// bodies are light too, but their lamps are lighter).
bool Renderer::painted_lamp(const Part& part, std::array<float, 3>& at) const {
    constexpr float kCell = 8.0f;        // the patches are made of cubes of this size
    constexpr size_t kLampCells = 40;    // the least a lamp covers (the smallest, AUTO05's: 68)
    constexpr int kSteps = 40;           // samples along a triangle's edge
    struct Sample {
        float p[3];
        int light;
    };
    const MaterialLibrary& lib = *track_->materials;
    std::vector<Sample> samples;
    double marked[4]{};  // the marked texels' samples: position sum, weight
    for (const Face& f : part.faces) {
        const Material* m = lib.find(f.material);
        if (!m || m->type == 14 || m->width <= 0 || m->height <= 0) continue;
        if (f.normal[2] <= 0) continue;  // (pointing in: facing forward)
        const bool paint = f.normal[2] >= 820 && f.normal[1] <= 8192;  // (2.14: not nearly level, nor facing down)
        const size_t mi = size_t(m - lib.materials().data());
        const uint64_t key = mi < track_->object_textures.size() ? track_->object_textures[mi].key : 0;
        const int frames = std::max(1, texture_frames(*m));
        for (size_t k = 1; k + 1 < f.count; ++k) {
            const size_t id[3] = {f.vtx[0], f.vtx[k], f.vtx[k + 1]};
            if (std::max({id[0], id[1], id[2]}) >= std::min(part.vertices.size(), part.uvs.size())) continue;
            const Vec3i16 &A = part.vertices[id[0]], &B = part.vertices[id[1]], &C = part.vertices[id[2]];
            const double e[3] = {double(B.x - A.x), double(B.y - A.y), double(B.z - A.z)}, g[3] = {double(C.x - A.x), double(C.y - A.y), double(C.z - A.z)};
            const double area = std::hypot(e[1] * g[2] - e[2] * g[1], e[2] * g[0] - e[0] * g[2], e[0] * g[1] - e[1] * g[0]);
            for (int a = 0; a <= kSteps; ++a)
                for (int b = 0; a + b <= kSteps; ++b) {
                    const float w[3] = {float(a) / kSteps, float(b) / kSteps, float(kSteps - a - b) / kSteps};
                    Sample s{};
                    float u = 0, v = 0;
                    for (size_t j = 0; j < 3; ++j) {
                        const Vec3i16& q = part.vertices[id[j]];
                        s.p[0] += w[j] * float(q.x), s.p[1] += w[j] * float(q.y), s.p[2] += w[j] * float(q.z);
                        u += w[j] * float(part.uvs[id[j]][0]), v += w[j] * float(part.uvs[id[j]][1]);
                    }
                    s.p[0] = std::fabs(s.p[0]);
                    if (s.p[0] < 100.0f) continue;
                    const int tu = int(u * float(m->width) / 256.0f), tv = int(v * float(m->height) / 256.0f);
                    for (const LampTexels& l : kLampTexels) {
                        if (l.key != key || tu < l.u0 || tu > l.u1 || tv < l.v0 || tv > l.v1) continue;
                        for (size_t j = 0; j < 3; ++j) marked[j] += area * double(s.p[j]);
                        marked[3] += area;
                    }
                    if (!paint) continue;
                    s.light = 255;
                    for (const int frame : {2, 6}) {  // (each scheme's, not braking)
                        const auto& c = track_->palette[lib.texel(*m, tu, tv, frame % frames)];
                        const int lo = std::min({int(c.r), int(c.g), int(c.b)}), hi = std::max({int(c.r), int(c.g), int(c.b)});
                        s.light = (hi - lo) * 20 > hi * 7 ? 0 : std::min(s.light, lo);
                    }
                    if (s.light >= 120) samples.push_back(s);
                }
        }
    }
    if (marked[3] > 0) {
        for (size_t k = 0; k < 3; ++k) at[k] = float(marked[k] / marked[3]);
        return true;
    }
    for (int least = 180; least >= 120; least -= 20) {
        std::map<std::array<int, 3>, std::array<float, 4>> cells;  // by cube: its samples' sum and number
        for (const Sample& s : samples) {
            if (s.light < least) continue;
            auto& c = cells[{int(std::floor(s.p[0] / kCell)), int(std::floor(s.p[1] / kCell)), int(std::floor(s.p[2] / kCell))}];
            for (size_t k = 0; k < 3; ++k) c[k] += s.p[k];
            c[3] += 1.0f;
        }
        size_t best = 0;
        while (!cells.empty()) {
            // a patch: the cubes that touch
            std::vector<std::pair<std::array<int, 3>, std::array<float, 4>>> patch(1, *cells.begin());
            cells.erase(cells.begin());
            for (size_t i = 0; i < patch.size(); ++i) {
                const std::array<int, 3> c = patch[i].first;
                for (int n = 0; n < 27; ++n) {
                    const auto it = cells.find({c[0] + n % 3 - 1, c[1] + n / 3 % 3 - 1, c[2] + n / 9 - 1});
                    if (it == cells.end()) continue;
                    patch.push_back(*it);
                    cells.erase(it);
                }
            }
            if (patch.size() < kLampCells || patch.size() <= best) continue;
            std::array<float, 3> mid{};
            for (const auto& [c, sum] : patch)
                for (size_t k = 0; k < 3; ++k) mid[k] += sum[k] / sum[3] / float(patch.size());
            if (mid[0] < 140.0f) continue;  // (a racing number's end)
            best = patch.size();
            at = mid;
        }
        if (best) return true;
    }
    return false;
}

static constexpr float kHeadlightDip = 0.04f;  // (how far down a headlight without a beam shines, to 1 ahead: the night cars' beams, 0.031 .. 0.051)

// The headlights of a car with beams (MAP4's cars: a part's faces of material type 14, two
// beams): one each side, at the front of the beams' near end there (the car's own nose behind it),
// shining straight ahead and down as the beams do, from their near end's middle to their far end's
// (the beams' far ends cross over: only their height and length are taken).
const Renderer::HeadlightModel& Renderer::headlight_model(const Model& model) {
    auto it = headlight_models_.find(&model);
    if (it != headlight_models_.end()) return it->second;
    HeadlightModel hm;
    const MaterialLibrary* lib = track_ && track_->materials ? &*track_->materials : nullptr;
    for (size_t pi = 0; pi < model.parts.size() && lib && hm.part < 0; ++pi) {
        const Part& part = model.parts[pi];
        std::vector<size_t> vs;
        for (const Face& f : part.faces) {
            const Material* mat = lib->find(f.material);
            if (!mat || mat->type != 14) continue;
            for (size_t i = 0; i < f.count; ++i)
                if (f.vtx[i] < part.vertices.size()) vs.push_back(f.vtx[i]);
        }
        if (vs.empty()) continue;
        std::sort(vs.begin(), vs.end());
        vs.erase(std::unique(vs.begin(), vs.end()), vs.end());
        float zlo = 1e30f, zhi = -1e30f;
        for (const size_t v : vs) zlo = std::min(zlo, float(part.vertices[v].z)), zhi = std::max(zhi, float(part.vertices[v].z));
        const float zmid = 0.5f * (zlo + zhi);
        for (const int side : {-1, 1}) {
            float near_sum[3]{}, far_sum[3]{}, front = 0.0f;
            int nn = 0, nf = 0;
            for (const size_t v : vs) {
                const Vec3i16& p = part.vertices[v];
                const bool is_near = (float(p.z) > zmid) == (zhi + zlo < 0.0f);  // (the end nearer the car's middle)
                if (is_near && (p.x < 0 ? -1 : 1) != side) continue;
                float* s = is_near ? near_sum : far_sum;
                s[0] += p.x, s[1] += p.y, s[2] += p.z;
                if (is_near) {
                    ++nn;
                    front = std::max(front, std::fabs(float(p.z)));
                } else {
                    ++nf;
                }
            }
            if (!nn || !nf) continue;
            std::array<float, 6> l{};
            for (int c = 0; c < 3; ++c) {
                l[size_t(c)] = near_sum[c] / float(nn);
                l[size_t(c) + 3] = far_sum[c] / float(nf) - l[size_t(c)];
            }
            l[3] = 0.0f;
            // (at the front of it: the nose behind)
            l[2] = zhi + zlo < 0.0f ? -front : front;
            hm.lights.push_back(l);
        }
        if (hm.lights.empty()) continue;
        hm.part = int(pi);
        // their lamps: as painted, the same on both sides (none found: at the part's front)
        std::array<float, 3> lamp{};
        const bool painted = painted_lamp(part, lamp);
        for (const auto& l : hm.lights) {
            if (painted) {
                hm.lamps.push_back({l[0] < 0 ? -lamp[0] : lamp[0], lamp[1], lamp[2]});
                continue;
            }
            float front = 0.0f;
            for (const Face& f : part.faces) {
                const Material* mat = lib->find(f.material);
                if (mat && mat->type == 14) continue;
                for (size_t i = 0; i < f.count; ++i)
                    if (f.vtx[i] < part.vertices.size()) front = l[2] < 0 ? std::min(front, float(part.vertices[f.vtx[i]].z)) : std::max(front, float(part.vertices[f.vtx[i]].z));
            }
            hm.lamps.push_back({l[0], l[1], front});
        }
        hm.beams = true;
    }
    if (hm.part < 0 && model.car && lib) find_headlights(model, hm);
    return headlight_models_.emplace(&model, std::move(hm)).first->second;
}

// The headlights of a car without beams (every track's but the night one's), for when they are
// switched on: where its lamps are painted (on whichever part of the bodywork they are, near its
// front), or else where lamps usually are on its largest part; shining ahead and a little down, as
// the beams do.
void Renderer::find_headlights(const Model& model, HeadlightModel& hm) const {
    struct Body {
        size_t part;
        float wide, length, front;
        std::array<float, 3> usual;
    };
    std::vector<Body> body;
    float front = 1e9f;
    for (size_t pi = 0; pi < model.parts.size(); ++pi) {
        const Part& part = model.parts[pi];
        if (part.wheel || part.vertices.empty() || part.faces.empty()) continue;
        Vec3i16 lo = part.vertices[0], hi = lo;
        for (const Vec3i16& v : part.vertices) {
            lo.x = std::min(lo.x, v.x), lo.y = std::min(lo.y, v.y), lo.z = std::min(lo.z, v.z);
            hi.x = std::max(hi.x, v.x), hi.y = std::max(hi.y, v.y), hi.z = std::max(hi.z, v.z);
        }
        // (its front is towards -z)
        const float wide = float(hi.x - lo.x), high = float(hi.y - lo.y), length = float(hi.z - lo.z);
        body.push_back({pi, wide, length, float(lo.z), {0.36f * wide, float(lo.y) + 0.45f * high, float(lo.z)}});
        front = std::min(front, float(lo.z));
    }
    if (body.empty()) return;
    std::sort(body.begin(), body.end(), [](const Body& a, const Body& b) { return a.wide * a.length > b.wide * b.length; });
    std::array<float, 3> lamp = body[0].usual;
    hm.part = int(body[0].part);
    for (const Body& b : body) {
        std::array<float, 3> at{};
        bool found = painted_lamp(model.parts[b.part], at) && at[2] < front + 300.0f && at[0] >= 140.0f;
        for (const Face& f : model.parts[b.part].faces) {
            const Material* m = found ? nullptr : track_->materials->find(f.material);
            const size_t mi = m ? size_t(m - track_->materials->materials().data()) : track_->object_textures.size();
            if (mi >= track_->object_textures.size()) continue;
            for (const FoldedLamp& l : kFoldedLamps)
                if (l.key == track_->object_textures[mi].key) at = {l.at[0], l.at[1], l.at[2]}, found = true;
        }
        if (!found) continue;
        lamp = at;
        hm.part = int(b.part);
        break;
    }
    for (const float side : {-1.0f, 1.0f}) {
        // (the light from ahead of the nose, as the beams begin: it is not to light the car itself)
        hm.lights.push_back({side * lamp[0], lamp[1] * 0.65f, front - 200.0f, 0.0f, -kHeadlightDip, -1.0f});
        hm.lamps.push_back({side * lamp[0], lamp[1], lamp[2]});
    }
}

void Renderer::draw_model_into(Geo& g, const Model& model, const Pose& pose, const std::vector<bool>* part_mask) {
    const int env_off_x = g.env[0], env_off_z = g.env[1];
    // Nothing of it on screen?
    if (model.radius >= 0) {
        float cx, cy, cz;
        apply(view_, pose.x - cam_->x, pose.y - cam_->y, pose.z - cam_->z, cx, cy, cz);
        if (!sphere_visible(cx, cy, cz, model.radius)) return;
    }
    ++g.stats.objects;
    g.edge_slack = pose.seal_edges ? kEdgeSlack * float(fb_->height()) / 200.0f : 0.0f;

    const Mat3 rot = pose_rotation(pose);
    const MaterialLibrary* lib = track_->materials ? &*track_->materials : nullptr;
    std::array<ClipVert, 6> poly;
    const auto part_frame = [&](size_t pi, Mat3& prot, float& ox, float& oy, float& oz) { this->part_frame(model, pose, rot, pi, prot, ox, oy, oz); };
    // A car: its parts in the original's order (cell_load_objects sorts them by
    // object_compute_depth's key): far to near by the distance of the part's centre, the
    // tyres (three-letter names ending in i) as if 4000 units further and the hub discs
    // (ending in x) 1000, so the wheels come first and the bodywork goes over them.
    const bool painter = model.car && !pose.billboard && !car_depth_;
    const bool car_by_depth = model.car && !pose.billboard && car_depth_;
    g.car = 0;
    g.painter = painter;
    g.car_by_depth = car_by_depth && sink_;
    g.ground = g.car_by_depth ? ground_under(pose, rot) : std::array<float, 3>{};
    g.paint = pose.paint;
    g.bias_test_only = pose.bias_test_only;
    std::vector<size_t>& part_order = g.part_order;
    part_order.clear();
    for (size_t pi = 0; pi < model.parts.size(); ++pi) part_order.push_back(pi);
    if (painter) {
        std::vector<float>& keys = g.part_keys;
        keys.assign(model.parts.size(), 0.0f);
        for (size_t pi = 0; pi < model.parts.size(); ++pi) {
            const Part& p = model.parts[pi];
            Mat3 prot;
            float ox, oy, oz, cx, cy, cz;
            part_frame(pi, prot, ox, oy, oz);
            apply(prot, float(p.bound_x), float(p.bound_y), float(p.bound_z), cx, cy, cz);
            cx += ox; cy += oy; cz += oz;
            float key = -std::sqrt(cx * cx + cy * cy + cz * cz);
            if (p.name.size() == 3 && p.name[0] != 'A' && p.name[0] != 'a') key += p.name[2] == 'i' ? -4000.0f : p.name[2] == 'x' ? -1000.0f : 0.0f;
            keys[pi] = key;
        }
        std::stable_sort(part_order.begin(), part_order.end(), [&](size_t a, size_t b) { return keys[a] < keys[b]; });
    }
    int part_count = 0;
    for (const size_t pi : part_order) {
        if (part_mask && (pi >= part_mask->size() || !(*part_mask)[pi])) continue;
        // (1..15 in drawing order; bit 4: a card, bit 5: a wheel's part, which the later parts cover whatever
        // the depth, as in the original)
        if (painter) g.part = uint8_t(part_count++ % 15 + 1 + (model.parts[pi].wheel ? 32 : 0));
        const Part& full = model.parts[pi];
        Mat3 prot;
        float ox, oy, oz;
        part_frame(pi, prot, ox, oy, oz);
        if (full.radius >= 0) {
            float rx, ry, rz, cx, cy, cz;
            apply(prot, full.center[0], full.center[1], full.center[2], rx, ry, rz);
            apply(view_, rx + ox, ry + oy, rz + oz, cx, cy, cz);
            if (!sphere_visible(cx, cy, cz, full.radius)) continue;
        }
        // object_compute_depth's distant versions (--lod; the full part otherwise): from 4000
        // and 7000 units for track objects, from 12000 and 16000 for cars ('Z' parts count 8192
        // nearer)
        const Part* chosen = &full;
        if (lod_) {
            const auto& lods = model.lods;
            if (!lods[0].empty() || !lods[1].empty()) {
                float rx, ry, rz, cx, cy, cz;
                apply(prot, full.center[0], full.center[1], full.center[2], rx, ry, rz);
                apply(view_, rx + ox, ry + oy, rz + oz, cx, cy, cz);
                const float dist = std::sqrt(cx * cx + cy * cy + cz * cz);
                int level = 0;
                // (cell_load_objects: the instances with part poses, the cars, go through
                // object_compute_depth, 4000 and 7000 units; everything else through
                // object_compute_depth_dynamic, half the distance against 6000 and 8000)
                if (pose.dynamic) {
                    level = dist >= 7000.0f ? 2 : dist >= 4000.0f ? 1 : 0;
                } else {
                    const float key = -dist * 0.5f + (!full.name.empty() && full.name[0] == 'Z' ? 8192.0f : 0.0f);
                    level = key < -7999.0f ? 2 : key < -5999.0f ? 1 : 0;
                }
                if (level > 0 && !lods[size_t(level - 1)].empty() && pi < lods[size_t(level - 1)].size()) {
                    const LodPart& lp = lods[size_t(level - 1)][pi];
                    chosen = lp.same ? &full : lp.present ? &lp.part : nullptr;
                }
            }
        }
        if (!chosen) continue;
        const Part& part = *chosen;
        // A car's wheels: the original sorts an object's parts by distance and draws the
        // nearer wheels after the body, over the dark wheel-arch faces just outside them, and
        // the hub disc (..x, on the outside) after the tyre (..i).
        if (painter || car_by_depth) g.car = part.wheel ? 2 : 1;
        const float wheel_bias = car_by_depth ? car_wheel_bias_ : kWheelBias;
        const float bias = pose.depth_bias + (part.wheel && !painter ? wheel_bias + (part.name.back() == 'x' ? 16.0f : 0.0f) : 0.0f);
        if (trace_) {
            float bx, by, bz;
            apply(prot, float(part.bound_x), float(part.bound_y), float(part.bound_z), bx, by, bz);
            bx += ox; by += oy; bz += oz;
            g.source.part = uint16_t(pi);
            g.source.bias = bias;
            g.source.part_key = -std::sqrt(bx * bx + by * by + bz * bz) * 0.5f + (!part.name.empty() && part.name[0] == 'Z' ? 8192.0f : 0.0f);
        }
        const size_t nv = part.vertices.size();
        g.wx.resize(nv); g.wy.resize(nv); g.wz.resize(nv);
        for (size_t i = 0; i < nv; ++i) {
            float rx, ry, rz;
            apply(prot, part.vertices[i].x, part.vertices[i].y, part.vertices[i].z, rx, ry, rz);
            apply(view_, rx + ox, ry + oy, rz + oz, g.wx[i], g.wy[i], g.wz[i]);
        }
        if (pose.shifts && chosen == &full)
            for (const VertexShift& sh : *pose.shifts) {
                if (sh.part != pi || sh.vertex >= nv) continue;
                const Vec3i16& v = part.vertices[sh.vertex];
                float rx, ry, rz;
                apply(prot, float(v.x) + sh.dx, float(v.y) + sh.dy, float(v.z) + sh.dz, rx, ry, rz);
                apply(view_, rx + ox, ry + oy, rz + oz, g.wx[sh.vertex], g.wy[sh.vertex], g.wz[sh.vertex]);
            }
        // Reflection UVs (object_transform_float): the view direction to the vertex reflected
        // off the vertex normal, u from its x and v from its z, 127 * component + 127 - scroll.
        const bool env = (part.flags & 0x2000) && part.vertex_normals.size() >= nv;
        if (env) {
            g.env_uv.resize(nv);
            for (size_t i = 0; i < nv; ++i) {
                const auto& n0 = part.vertex_normals[i];
                float rnx, rny, rnz, nx, ny, nz;
                apply(prot, n0[0], n0[1], n0[2], rnx, rny, rnz);
                apply(view_, rnx, rny, rnz, nx, ny, nz);
                const double len = std::sqrt(double(g.wx[i]) * g.wx[i] + double(g.wy[i]) * g.wy[i] + double(g.wz[i]) * g.wz[i]);
                const double vx = len > 0 ? g.wx[i] / len : 0, vy = len > 0 ? g.wy[i] / len : 0, vz = len > 0 ? g.wz[i] / len : 0;
                const double d2 = 2.0 * (vx * nx + vy * ny + vz * nz);
                const double rx = double(nx) * d2 - vx, rz = double(nz) * d2 - vz;
                g.env_uv[i] = {int(std::lrint(rx * 127.0)) + 127 - env_off_x, int(std::lrint(rz * 127.0)) + 127 - env_off_z};
            }
        }
        // A car's faces in the order of the part's list for where the eye is, in the part's
        // own space (the transpose of its rotation turns the way to the camera back into it).
        // Every other object: only the faces that are in that list (a few faces are left out
        // of some directions, and would show as stray polygons from there).
        const std::vector<uint16_t>* order = nullptr;
        int list_index = -1;
        if (!pose.billboard) {
            const float ex = -(prot.m[0][0] * ox + prot.m[1][0] * oy + prot.m[2][0] * oz);
            const float ey = -(prot.m[0][1] * ox + prot.m[1][1] * oy + prot.m[2][1] * oz);
            const float ez = -(prot.m[0][2] * ox + prot.m[1][2] * oy + prot.m[2][2] * oz);
            list_index = draw_order_index(ex, ey, ez);
            const auto& list = part.draw_order[size_t(list_index)];
            if (painter && !list.empty()) order = &list;
        }
        // (ours) A car part's cards (Face::card: thin fins and supports modelled as a face per
        // side) after its other faces, as a part of their own: covered by those only where
        // behind them. In the original's order a later face of the part can paint over one,
        // which the black car's spoiler supports show, one coming and going with the angle.
        std::vector<uint16_t>& seq = g.face_seq;
        seq.clear();
        const bool cards_after = painter && car_cards_ && !part.wheel;
        const size_t face_count = order ? order->size() : part.faces.size();
        for (size_t fi = 0; fi < face_count; ++fi) {
            const uint16_t k = order ? (*order)[fi] : uint16_t(fi);
            if (!(cards_after && k < part.faces.size() && part.faces[k].card)) seq.push_back(k);
        }
        const size_t card_start = seq.size();
        if (cards_after)
            for (size_t fi = 0; fi < face_count; ++fi) {
                const uint16_t k = order ? (*order)[fi] : uint16_t(fi);
                if (k < part.faces.size() && part.faces[k].card) seq.push_back(k);
            }
        for (size_t si = 0; si < seq.size(); ++si) {
            // (each card a part of its own: the wing, its fins and its supports are all cards,
            // and they cover each other by depth too)
            if (si >= card_start && si > 0) g.part = uint8_t(part_count++ % 15 + 1 + 16);
            const Face& f = part.faces[seq[si]];
            if (g.meshed && (mesh_face(model, part, f, lib ? lib->find(f.material) : nullptr) || pane_face(model, part, f, lib ? lib->find(f.material) : nullptr))) continue;
            if ((headlights_on_ || pose.headlights == Pose::Headlights::Off) && model.car && lib && lib->find(f.material) && lib->find(f.material)->type == 14) continue;  // (their headlights instead)
            if (g.meshed && !light_cones_ && light_cone_face(model, part, f, lib ? lib->find(f.material) : nullptr)) continue;
            if (g.animated && !part.frames.empty() && object_face(part, f, lib ? lib->find(f.material) : nullptr)) continue;
            if (g.object && object_face(part, f, lib ? lib->find(f.material) : nullptr)) continue;
            if (face_lists_ && list_index >= 0 && !((f.lists >> list_index) & 1)) continue;
            if (trace_) {
                g.source.face = seq[si];
                g.source.list_pos = int32_t(si);
                if (list_index >= 0) {
                    const auto& list = part.draw_order[size_t(list_index)];
                    const auto at = std::find(list.begin(), list.end(), seq[si]);
                    if (at != list.end()) g.source.list_pos = int32_t(at - list.begin());
                }
            }
            // Back-face test like object_build_polygons: dot(vertex - eye, normal) >= 0 draws.
            float nx, ny, nz;
            apply(prot, float(f.normal[0]), float(f.normal[1]), float(f.normal[2]), nx, ny, nz);
            float cnx, cny, cnz;
            apply(view_, nx, ny, nz, cnx, cny, cnz);
            const size_t v0 = f.vtx[0];
            // (render_patch_cull_jge: the animated objects' parts keep the other side.)
            if (v0 >= nv) continue;
            const float facing = g.wx[v0] * cnx + g.wy[v0] * cny + g.wz[v0] * cnz;
            // A folded face: each triangle of its fan by its own side (the stored normals
            // point against the corners' turning sense, so a triangle shows where its first
            // corner lies on the negative side of its own cross product).
            uint32_t halves = 0;  // bit t: fan triangle t faces the eye (0: not a folded face)
            bool split = false;
            if (f.folded && folded_faces_) {
                uint32_t all = 0;
                for (int k = 1; k + 1 < f.count && k < 5; ++k) {
                    const size_t vb = f.vtx[size_t(k)], vc = f.vtx[size_t(k + 1)];
                    if (vb >= nv || vc >= nv) continue;
                    const float ux = g.wx[vb] - g.wx[v0], uy = g.wy[vb] - g.wy[v0], uz = g.wz[vb] - g.wz[v0];
                    const float wx = g.wx[vc] - g.wx[v0], wy = g.wy[vc] - g.wy[v0], wz = g.wz[vc] - g.wz[v0];
                    const float side = g.wx[v0] * (uy * wz - uz * wy) + g.wy[v0] * (uz * wx - ux * wz) + g.wz[v0] * (ux * wy - uy * wx);
                    all |= 1u << (k - 1);
                    if (side <= 0) halves |= 1u << (k - 1);
                }
                if (halves == 0) continue;
                split = halves != all;
            } else if (part.frames.empty() ? facing < 0 : facing >= 0) {
                continue;
            }
            const Material* mat = lib ? lib->find(f.material) : nullptr;
            size_t n = 0;
            float depth = 0;
            for (int i = 0; i < f.count && i < 6; ++i) {
                const size_t vi = f.vtx[size_t(i)];
                if (vi >= nv) { n = 0; break; }
                ClipVert cv{g.wx[vi], g.wy[vi], g.wz[vi], 0, 0};
                if (sink_) {
                    // (the hardware renderer's reflections: the corner's normal in camera space)
                    const auto& sn = f.smooth[size_t(i)];
                    float rnx, rny, rnz;
                    apply(prot, sn[0], sn[1], sn[2], rnx, rny, rnz);
                    apply(view_, rnx, rny, rnz, cv.nx, cv.ny, cv.nz);
                }
                if (mat && env && (mat->type >> 1) == 5) {
                    cv.u = float(g.env_uv[vi][0]) * float(mat->width) / 256.0f;
                    cv.v = float(g.env_uv[vi][1]) * float(mat->height) / 256.0f;
                } else if (mat && vi < part.uvs.size()) {
                    cv.u = uv_at(part, vi, 0) * float(mat->width) / 256.0f;  // (u * width) >> 5 with 3 fraction bits
                    cv.v = uv_at(part, vi, 1) * float(mat->height) / 256.0f;
                }
                depth = std::max(depth, -cv.z);
                poly[n++] = cv;
            }
            if (n < 3) continue;
            ++g.stats.faces;
            // (a car by depth) the black linings of its wheel arches, which stick out past the bodywork
            // and the wheels: as if further away
            const float lining = car_by_depth && !part.wheel && mat && lib && linings_[size_t(mat - lib->materials().data())] ? -car_lining_bias_ : 0.0f;
            // (its underside too: that is only in front of a wheel where it is nearer)
            if (g.car_by_depth) {
                const float len = std::sqrt(float(f.normal[0]) * f.normal[0] + float(f.normal[1]) * f.normal[1] + float(f.normal[2]) * f.normal[2]);
                g.part = part.wheel || lining != 0.0f || (float(f.normal[1]) > 0.5f * len && !(mat && texture_has_holes(*mat))) ? 1 : 0;
            }
            const Mode mode = material_mode(mat);
            if (split && n == size_t(f.count)) {
                // only the halves that face the eye, as triangles
                for (size_t k = 1; k + 1 < n; ++k) {
                    if (!((halves >> (k - 1)) & 1)) continue;
                    const std::array<ClipVert, 3> tri{poly[0], poly[k], poly[k + 1]};
                    if (mode == Mode::Translucent || mode == Mode::Darken) {
                        g.deferred.push_back({uint32_t(g.deferred_verts.size()), 3u, mat, f.color, pose.animation, pose.reflection, depth, bias});
                        g.deferred_verts.insert(g.deferred_verts.end(), tri.begin(), tri.end());
                    } else {
                        draw_polygon(g, tri.data(), 3, mat, f.color, pose.animation, pose.reflection, bias + lining, seal_all_edges_ ? uint8_t(0xff) : uint8_t(0));
                    }
                }
                continue;
            }
            if (mode == Mode::Translucent || mode == Mode::Darken) {
                g.deferred.push_back({uint32_t(g.deferred_verts.size()), uint32_t(n), mat, f.color, pose.animation,
                                     pose.reflection, depth, bias});
                g.deferred_verts.insert(g.deferred_verts.end(), poly.begin(), poly.begin() + ptrdiff_t(n));
                continue;
            }
            draw_polygon(g, poly.data(), n, mat, f.color, pose.animation, pose.reflection, bias + lining, seal_all_edges_ ? uint8_t(0xff) : uint8_t(f.open_edges | (f.strip ? 0x40 : 0)));
        }
    }
}

RenderStats Renderer::finish() {
    Geo& g = geo_;
    if (skip_) return g.stats;
    flush_geometry();
    g.edge_slack = 0;
    // Translucent polygons do not write depth; draw them far to near over the opaque scene.
    std::stable_sort(g.deferred.begin(), g.deferred.end(),
                     [](const Deferred& a, const Deferred& b) { return a.depth > b.depth; });
    for (const Deferred& d : g.deferred)
        draw_polygon(g, g.deferred_verts.data() + d.first, d.count, d.mat, d.color, d.animation, d.reflection, d.depth_bias, 0);
    g.deferred.clear();
    g.deferred_verts.clear();
    if (sink_) {
        // the hardware renderer fills the pixels
        SceneFrame f = scene_frame();
        f.objects = &objects_;
        f.object_parts = &object_parts_;
        f.headlights = headlights_on_ ? &headlights_ : nullptr;
        backdrop_ = nullptr;
        for (size_t k = 0; k < job_count_; ++k) {
            const Geo& o = job_geo_[k];
            if (o.tris.empty()) continue;
            const SceneBatch::Kind kind = o.painter ? SceneBatch::Painter : o.car_by_depth ? SceneBatch::Car : o.bias_test_only ? SceneBatch::BiasTest : SceneBatch::Normal;
            f.batches.push_back({kind, o.tris.data(), o.tris.size(), o.fills.data(), o.tri_normals.size() == o.tris.size() ? o.tri_normals.data() : nullptr, trace_ ? o.sources.data() : nullptr});
        }
        if (!g.tris.empty()) f.batches.push_back({SceneBatch::Deferred, g.tris.data(), g.tris.size(), g.fills.data(), g.tri_normals.size() == g.tris.size() ? g.tri_normals.data() : nullptr});
        sink_->draw_scene(f);
        g.tris.clear();
        g.tri_normals.clear();
        g.tri_rows.clear();
        g.fills.clear();
        g.sources.clear();
        job_count_ = 0;
        return g.stats;
    }
    // Fill the pixels: bands of rows, several per thread so that the busy parts of the
    // screen are shared out.
    if (!pool_) pool_ = std::make_unique<WorkerPool>();
    const int h = fb_->height();
    const int bands = std::max(1, std::min(h / 4, pool_->threads() * 6));
    if (!fill_rows_) set_fill_path(FillPath::Auto);
    detail::FillContext ctx{};
    ctx.pixels = fb_->pixels();
    ctx.depth = depth_.data();
    ctx.width = fb_->width();
    ctx.height = h;
    ctx.lib = track_->materials ? &*track_->materials : nullptr;
    ctx.shade = track_->shade_table.data();
    ctx.darken = track_->darken.data();
    ctx.fade = fade_;
    ctx.fade_iz = fade_iz_;
    ctx.fade_start = fade_start_;
    ctx.fade_range = fade_range_;
    ctx.mip_sharpness = mip_sharpness_;
    ctx.car_slack = car_slack_;
    pool_->run(bands, [&](int b) {
        const prof::Zone band_zone("fill band");
        const int y0 = h * b / bands, y1 = h * (b + 1) / bands;
        // (cleared here, the band's rows are still in the cache when its polygons are filled:
        // only the depths; the sky comes after the solid polygons, where none of them is)
        if (clear_at_finish_) std::fill(depth_.begin() + ptrdiff_t(y0) * fb_->width(), depth_.begin() + ptrdiff_t(y1) * fb_->width(), 0.0f);
        // the triangles that reach the band, in drawing order: every job's, then the
        // translucent polygons (which mix with what is under them, the sky too)
        static thread_local std::vector<detail::TriRef> list;
        list.clear();
        auto collect = [&](const Geo& o) {
            const Tri* const tris = o.tris.data();
            const Fill* const fills = o.fills.data();
            const std::array<int, 2>* const rows = o.tri_rows.data();
            for (size_t i = 0, n = o.tri_rows.size(); i < n; ++i)
                if (rows[i][1] >= y0 && rows[i][0] < y1) list.push_back({tris + i, fills + tris[i].fill});
        };
        const int w = fb_->width();
        for (size_t k = 0; k < job_count_; ++k) {
            const Geo& o = job_geo_[k];
            if (!o.painter) {
                collect(o);
                continue;
            }
            // a car: what came before it, then the car on its own, then its depths (written
            // negated, so that its later polygons cover its earlier ones) put right
            fill_rows_(ctx, y0, y1, list.data(), list.size());
            list.clear();
            collect(o);
            fill_rows_(ctx, y0, y1, list.data(), list.size());
            int bx0 = w, bx1 = -1, by0 = y1, by1 = y0 - 1;
            for (const detail::TriRef& r : list) {
                bx0 = std::min(bx0, r.tri->x0);
                bx1 = std::max(bx1, r.tri->x1);
                by0 = std::min(by0, r.tri->y0);
                by1 = std::max(by1, r.tri->y1);
            }
            bx0 = std::max(bx0, 0);
            bx1 = std::min(bx1, w - 1);
            for (int y = std::max(by0, y0); y <= std::min(by1, y1 - 1); ++y) {
                float* const drow = depth_.data() + size_t(y) * size_t(w);
                for (int x = bx0; x <= bx1; ++x) drow[x] = std::fabs(drow[x]);
            }
            list.clear();
        }
        fill_rows_(ctx, y0, y1, list.data(), list.size());
        if (clear_at_finish_) sky_rows(y0, y1);
        list.clear();
        collect(g);
        fill_rows_(ctx, y0, y1, list.data(), list.size());
    });
    g.tris.clear();
    g.tri_normals.clear();
    g.tri_rows.clear();
    g.fills.clear();
    job_count_ = 0;
    return g.stats;
}

void Renderer::draw_background(const PcxImage& bck, const Camera& cam, Framebuffer& fb) {
    draw_background_rows(bck, cam, fb, 0, fb.height());
}

namespace {
// The panorama column at the left of the original's view: a column for every two of the yaw's
// 2048 steps, twice round in a full turn (512 columns each time).
float sky_offset(const Camera& cam) {
    const float yaw = std::fmod(std::fmod(cam.yaw, 2048.0f) + 2048.0f, 2048.0f);
    return std::fmod((2047.0f - yaw) * 0.5f + 512.0f, 512.0f);
}
} // namespace

void Renderer::background_columns(const PcxImage& bck, const Camera& cam, const Framebuffer& fb, std::vector<int>& column) {
    column.clear();
    if (bck.width <= 0 || bck.height <= 0) return;
    const float scale = float(fb.height()) / 200.0f;
    const int yaw = int(std::lround(cam.yaw)) & 0x7ff;
    const int x_offset = ((0x7ff - yaw) >> 1) & 0x1ff;
    column.resize(size_t(fb.width()));
    if (cam.fine_sky) {
        // (ours) the panorama follows the yaw exactly, not a whole column at a time: on a
        // large picture a column is several pixels, and a slow turn showed every step
        const float offset = sky_offset(cam);
        const float cx = float(fb.width()) * 0.5f + cam.shift_x * fb.unit_x();
        const float across = fb.wide ? 1.0f / fb.unit_x() : 320.0f / float(fb.width());
        const float first = fb.wide ? offset + 160.0f - cx * across : offset;
        for (int x = 0; x < fb.width(); ++x) {
            const int c = int(std::floor(first + float(x) * across)) % bck.width;
            column[size_t(x)] = c < 0 ? c + bck.width : c;
        }
        return;
    }
    if (fb.wide) {
        // square pixels: the 320 columns the original shows in the middle, more of the
        // panorama either side of them
        const float cx = float(fb.width()) * 0.5f + cam.shift_x * fb.unit_x(), across = 1.0f / fb.unit_x();
        for (int x = 0; x < fb.width(); ++x) {
            const int c = (x_offset + 160 + int(std::floor((float(x) - cx) * across))) % bck.width;
            column[size_t(x)] = c < 0 ? c + bck.width : c;
        }
        return;
    }
    for (int x = 0; x < fb.width(); ++x)
        column[size_t(x)] = (x_offset + int(float(x) / scale * 320.0f / (float(fb.width()) / scale))) % bck.width;
}

void Renderer::draw_background_rows(const PcxImage& bck, const Camera& cam, Framebuffer& fb, int y0, int y1) {
    std::vector<int> column;
    background_columns(bck, cam, fb, column);
    if (!column.empty()) draw_background_rows(bck, cam, fb, y0, y1, column.data(), false, nullptr);
}

void Renderer::draw_background_rows(const PcxImage& bck, const Camera& cam, Framebuffer& fb, int y0, int y1, const int* column, bool tilt,
                                    const float* depth) {
    const float scale = float(fb.height()) / 200.0f;
    // Horizon: projection centre + focal * sin(pitch) (matched against frozen frames of the original).
    const float horizon = (cam.center_y + cam.focal * std::sin(cam.pitch * kAngle)) * scale;
    const float top = horizon - 234.0f * scale;
    const uint8_t fill = bck.pixels[size_t(bck.height - 1) * bck.width];
    const int w = fb.width();
    // The camera rolled (a banked car): the panorama turns about the projection centre with
    // the rest of the scene (ours). The scene's roll turns a point at (ux, uy) from the centre
    // to (c ux + s uy, -s ux + c uy); each pixel looks up the panorama where it came from.
    const float s2 = std::sin(cam.roll * kAngle), c2 = std::cos(cam.roll * kAngle);
    if (tilt && s2 != 0.0f) {
        const float cx = float(w) * 0.5f + cam.shift_x * fb.unit_x(), cy = cam.center_y * scale;
        const int yaw = int(std::lround(cam.yaw)) & 0x7ff;
        const float x_offset = cam.fine_sky ? sky_offset(cam) : float(((0x7ff - yaw) >> 1) & 0x1ff);
        // panorama columns per pixel across, and per pixel down (the turn takes place in the
        // original's columns and rows; with square pixels those are not the same size)
        const float across = fb.wide ? 1.0f / fb.unit_x() : 320.0f / (float(w) / scale) / scale;
        const float down = fb.wide ? 1.0f / scale : across;
        // the column in the middle of the picture, less what the sums below make of it
        const float mid = fb.wide ? 160.0f - cx * across : 0.0f;
        const int bw = bck.width, bh = bck.height;
        const uint8_t* const pixels = bck.pixels.data();
        // Along a row the panorama column and row change evenly: u = u0 + du x, v = v0 + dv x.
        const float du = c2 * across, dv = fb.wide ? s2 * across : s2 / scale;
        const bool pow2 = (bw & (bw - 1)) == 0;
        for (int y = y0; y < y1; ++y) {
            uint8_t* dst = &fb.at(0, y);
            const float* const drow = depth ? depth + size_t(y) * size_t(w) : nullptr;
            const float dy = float(y) - cy;
            const float u0 = fb.wide ? x_offset + mid + (cx - c2 * cx) * across - s2 * dy * down
                                     : x_offset + (cx - c2 * cx - s2 * dy) * across;
            const float v0 = fb.wide ? (cy + c2 * dy - top) / scale - s2 * cx * across : (cy - s2 * cx + c2 * dy - top) / scale;
            int x = 0;
            if (pow2) {
                // four pixels at a time; rounded down by way of a positive number (the picture
                // is some thousands of pixels across at most, a panorama column a few of them)
                const __m128 lane = _mm_setr_ps(0.0f, 1.0f, 2.0f, 3.0f);
                const __m128 vdu = _mm_set1_ps(du), vdv = _mm_set1_ps(dv);
                const __m128 ub = _mm_set1_ps(u0 + 65536.0f), vb = _mm_set1_ps(v0 + 65536.0f);
                const __m128i wrap = _mm_set1_epi32(bw - 1), up = _mm_set1_epi32(65536), rows = _mm_set1_epi32(bh);
                const int shift = int(std::lround(std::log2(double(bw))));
                for (; x + 4 <= w; x += 4) {
                    // (with a depth buffer: only the pixels nothing was drawn on)
                    const int open = drow ? _mm_movemask_ps(_mm_cmpeq_ps(_mm_loadu_ps(drow + x), _mm_setzero_ps())) : 15;
                    if (!open) continue;
                    const __m128 n = _mm_add_ps(_mm_set1_ps(float(x)), lane);
                    const __m128i iu = _mm_and_si128(_mm_cvttps_epi32(_mm_add_ps(ub, _mm_mul_ps(vdu, n))), wrap);
                    const __m128i iv = _mm_sub_epi32(_mm_cvttps_epi32(_mm_add_ps(vb, _mm_mul_ps(vdv, n))), up);
                    // inside the panorama: 0 <= row < its height
                    const __m128i inside = _mm_andnot_si128(_mm_srai_epi32(iv, 31), _mm_cmplt_epi32(iv, rows));
                    const __m128i at = _mm_and_si128(_mm_add_epi32(_mm_slli_epi32(iv, shift), iu), inside);
                    alignas(16) int32_t ats[4], in[4];
                    _mm_store_si128(reinterpret_cast<__m128i*>(ats), at);
                    _mm_store_si128(reinterpret_cast<__m128i*>(in), inside);
                    for (int j = 0; j < 4; ++j)
                        if (open & (1 << j)) dst[x + j] = in[j] ? pixels[size_t(ats[j])] : fill;
                }
            }
            for (; x < w; ++x) {
                if (drow && drow[x] != 0.0f) continue;
                const int sy = int(std::floor(v0 + dv * float(x)));
                if (sy < 0 || sy >= bh) {
                    dst[x] = fill;
                    continue;
                }
                int col = int(std::floor(u0 + du * float(x))) % bw;
                if (col < 0) col += bw;
                dst[x] = pixels[size_t(sy) * size_t(bw) + size_t(col)];
            }
        }
        return;
    }
    int drawn_sy = -1;                 // the panorama row of the last row drawn from it,
    const uint8_t* drawn = nullptr;    // and that row: the next rows are often the same
    for (int y = y0; y < y1; ++y) {
        const int sy = int(std::floor((float(y) - top) / scale));
        uint8_t* dst = &fb.at(0, y);
        if (depth) {
            // only the pixels nothing was drawn on (their depth is still nought)
            const float* const drow = depth + size_t(y) * size_t(w);
            const uint8_t* const src = sy < 0 || sy >= bck.height ? nullptr : bck.pixels.data() + size_t(sy) * size_t(bck.width);
            int x = 0;
            for (; x + 8 <= w; x += 8) {
                const int open = _mm_movemask_ps(_mm_cmpeq_ps(_mm_loadu_ps(drow + x), _mm_setzero_ps())) |
                                 _mm_movemask_ps(_mm_cmpeq_ps(_mm_loadu_ps(drow + x + 4), _mm_setzero_ps())) << 4;
                if (!open) continue;
                for (int j = 0; j < 8; ++j)
                    if (open & (1 << j)) dst[x + j] = src ? src[column[x + j]] : fill;
            }
            for (; x < w; ++x)
                if (drow[x] == 0.0f) dst[x] = src ? src[column[x]] : fill;
            continue;
        }
        if (sy < 0 || sy >= bck.height) {
            std::fill(dst, dst + w, fill);
            continue;
        }
        if (sy == drawn_sy) {
            std::memcpy(dst, drawn, size_t(w));
            continue;
        }
        const uint8_t* src = bck.pixels.data() + size_t(sy) * size_t(bck.width);
        for (int x = 0; x < w; ++x) dst[x] = src[column[x]];
        drawn_sy = sy;
        drawn = dst;
    }
}

void Renderer::draw_polygon(Geo& g, const ClipVert* in, size_t count, const Material* mat, uint8_t face_color, int32_t animation,
                            int32_t reflection, float depth_bias, uint8_t open_edges) {
    const Framebuffer& fb = *fb_;
    const MaterialLibrary* lib = track_->materials ? &*track_->materials : nullptr;
    // Clip against the near plane (a convex polygon gains at most one corner).
    std::array<ClipVert, 8> poly;
    std::array<bool, 8> sealed{};
    size_t n = 0;
    for (size_t i = 0; i < count; ++i) {
        const ClipVert& a = in[i];
        const ClipVert& b = in[(i + 1) % count];
        const bool ain = -a.z >= kNear, bin = -b.z >= kNear;
        // (the edge that leaves each corner keeps its seal; the edge along the near plane has none)
        const bool open = (open_edges >> i) & 1;
        if (ain) {
            sealed[n] = open;
            poly[n++] = a;
        }
        if (ain != bin) {
            const float t = (-kNear - a.z) / (b.z - a.z);
            sealed[n] = !ain && open;
            poly[n++] = {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, -kNear, a.u + (b.u - a.u) * t, a.v + (b.v - a.v) * t,
                         a.nx + (b.nx - a.nx) * t, a.ny + (b.ny - a.ny) * t, a.nz + (b.nz - a.nz) * t};
        }
    }
    if (n < 3) return;

    Mode mode = material_mode(mat);
    const bool has_texture = lib && mat && mat->width > 0 && mat->height > 0;
    if (!has_texture && (mode == Mode::Textured || mode == Mode::Transparent)) mode = Mode::Flat;
    if (mode == Mode::Translucent && (!has_texture || track_->shade_table.size() < 64 * 256)) return;

    const float scale = float(fb.height()) / 200.0f;
    const float f = cam_->focal * scale;
    const float fx = cam_->focal * fb.unit_x();
    const float cx = float(fb.width()) * 0.5f + cam_->shift_x * fb.unit_x(), cy = cam_->center_y * scale;
    std::array<Scr, 8> s;
    for (size_t i = 0; i < n; ++i) {
        const ClipVert& v = poly[i];
        const float d = 128.0f - v.z;  // the original projection: 128 / (128 + depth)
        const float iz = 1.0f / d;
        s[i] = {cx - v.x * fx * iz, cy - v.y * f * iz, iz, v.u * iz, v.v * iz};
    }

    Fill fill{};
    fill.mat = mat;
    fill.mode = int(mode);
    // --flat: average colour per material instead of texels.
    fill.use_texels = textures_ || mode == Mode::Translucent;
    fill.flat = mode == Mode::Flat && mat && (mat->type >> 1) == 4 ? face_color : (mat ? mat->color : 15);
    fill.writes_depth = mode != Mode::Translucent && mode != Mode::Darken;
    fill.depth_bias = depth_bias;
    fill.painter = g.painter ? 1 : 0;
    fill.part = g.painter || g.car_by_depth ? g.part : 0;
    if (g.car_by_depth && g.part == 0) std::copy(g.ground.begin(), g.ground.end(), fill.ground);
    fill.paint = g.paint ? 1 : 0;
    // (ours) a car's surfaces for the hardware renderer's reflections: 1 paint, 2 glass, 3 wheels
    fill.reflect = !g.car ? 0 : g.car == 2 ? 3 : mat && (mat->type >> 1) == 5 ? 2 : 1;
    fill.bias_test_only = g.bias_test_only ? 1 : 0;
    fill.edge_slack = fill.writes_depth ? g.edge_slack : 0.0f;
    fill.seal_behind = open_edges != 0xff;
    fill.cap_iz = pure_depth_ && fill.edge_slack > 0;
    // A painted line of the road, far enough to be thinner than a pixel, would be drawn in
    // dots (a pixel is filled when its centre is inside): it reaches past all its edges by what
    // it lacks to a pixel's width, over the road faces beside it. Only to three times its
    // real width, though: further still the lines thin out again, or a road seen from far
    // away would be more line than road.
    if (fill.edge_slack > 0 && open_edges != 0xff && (open_edges & 0x40)) {
        float area2 = 0, longest = 0;
        for (size_t i = 0; i < n; ++i) {
            const Scr& p = s[i];
            const Scr& q = s[(i + 1) % n];
            area2 += p.x * q.y - q.x * p.y;
            longest = std::max(longest, std::hypot(q.x - p.x, q.y - p.y));
        }
        const float width = longest > 0 ? std::fabs(area2) * 0.5f / longest : 0.0f;
        if (width < 1.0f) {
            fill.edge_slack = (std::min(1.0f, width * kStripWiden) - width) * 0.5f;
            fill.depth_bias += kStripBias;
            fill.seal_behind = false;
            fill.cap_iz = false;
            sealed.fill(true);
        }
    }    // mat10_draw takes its frame from the instance's +0x3c word, the others from the
    // animation phase (cell_begin).
    fill.frame = !mat ? 0
                 : (mat->type >> 1) == 5 ? int((int64_t(mat->frames) * reflection) >> 16)
                                         : material_frame(mat->frames, animation, anim_counter_);
    fill.wmask = fill.hmask = -1;
    if (has_texture) {
        // MaterialLibrary::texel without its checks, when the whole frame lies inside the data
        const uint32_t base = mat->frame_pixels.empty() ? mat->pixels
                                                        : mat->frame_pixels[size_t(fill.frame) % mat->frame_pixels.size()];
        const size_t end = size_t(base) + size_t(mat->height - 1) * 256 + size_t(mat->width);
        // (the fillers wrap u and v with 16-bit arithmetic; anything larger goes texel by texel)
        if (end <= lib->data().size() && mat->width <= 32767 && mat->height <= 32767) fill.texels = lib->data().data() + base;
        fill.wide_reads = end + 3 <= lib->data().size();
        fill.width = mat->width;
        fill.height = mat->height;
        fill.ubias = (16384 + mat->width - 1) / mat->width * mat->width;
        fill.vbias = (16384 + mat->height - 1) / mat->height * mat->height;
        if (clamp_edges_) {
            fill.clamp_uv = true;
            for (size_t i = 0; i < count; ++i)
                if (!(in[i].u >= 0 && in[i].u <= float(mat->width) && in[i].v >= 0 && in[i].v <= float(mat->height))) fill.clamp_uv = false;
        }
        fill.umagic = 65536 / mat->width;
        fill.vmagic = 65536 / mat->height;
        if (mipmaps_ && track_->mips && fill.texels && fill.use_texels && mode != Mode::Translucent)
            fill.mip = track_->mips->find(size_t(mat - lib->materials().data()), fill.frame);
        if ((mat->width & (mat->width - 1)) == 0) fill.wmask = mat->width - 1;
        if ((mat->height & (mat->height - 1)) == 0) fill.hmask = mat->height - 1;
    }
    const uint32_t fill_index = uint32_t(g.fills.size());
    bool used = false;

    // Fan triangulation; the triangles are filled in finish().
    for (size_t t = 1; t + 1 < n; ++t) {
        const Scr& a = s[0];
        const Scr& b = s[t];
        const Scr& c = s[t + 1];
        const float area = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
        if (std::fabs(area) < 1e-6f) continue;
        const int x0 = std::max(0, int(std::floor(std::min({a.x, b.x, c.x}))));
        const int x1 = std::min(fb.width() - 1, int(std::ceil(std::max({a.x, b.x, c.x}))));
        const int y0 = std::max(0, int(std::floor(std::min({a.y, b.y, c.y}))));
        const int y1 = std::min(fb.height() - 1, int(std::ceil(std::max({a.y, b.y, c.y}))));
        if (x0 > x1 || y0 > y1) continue;
        // (edge b-c is the polygon's edge t; c-a and a-b are its last and first edge in the
        // last and first triangle of the fan, and cuts through the polygon otherwise)
        const uint8_t seal = open_edges == 0xff ? uint8_t(7) : uint8_t((sealed[t] ? 1 : 0) | (t + 2 == n && sealed[n - 1] ? 2 : 0) | (t == 1 && sealed[0] ? 4 : 0));
        g.tris.push_back({a, b, c, y0, y1, x0, x1, fill_index, seal});
        if (sink_) {
            const ClipVert &pa = poly[0], &pb = poly[t], &pc = poly[t + 1];
            g.tri_normals.push_back({pa.nx, pa.ny, pa.nz, pb.nx, pb.ny, pb.nz, pc.nx, pc.ny, pc.nz});
        }
        g.tri_rows.push_back({y0, y1});
        used = true;
    }
    if (used) {
        g.fills.push_back(fill);
        if (trace_) g.sources.push_back(g.source);
    }
}

Mat3 placement_rotation(float ax, float ay, float az) { return rotation(ax, -ay, az); }

Mat3 view_matrix(const Camera& cam) {
    Mat3 v{};
    const float s0 = std::sin(cam.pitch * kAngle), c0 = std::cos(cam.pitch * kAngle);
    const float s1 = std::sin(cam.yaw * kAngle), c1 = std::cos(cam.yaw * kAngle);
    const float s2 = std::sin(cam.roll * kAngle), c2 = std::cos(cam.roll * kAngle);
    const float t = s1 * s0, u = c1 * s0;
    v.m[0][0] = c2 * c1 - t * s2;    v.m[0][1] = s2 * c0; v.m[0][2] = u * s2 + s1 * c2;
    v.m[1][0] = -(c2 * t + c1 * s2); v.m[1][1] = c2 * c0; v.m[1][2] = u * c2 - s1 * s2;
    v.m[2][0] = -(c0 * s1);          v.m[2][1] = -s0;     v.m[2][2] = c1 * c0;
    return v;
}

Camera cube_face_camera(float x, float y, float z, int face, float far_depth) {
    static constexpr float kYaw[6] = {0, 512, 1024, 1536, 0, 0}, kPitch[6] = {0, 0, 0, 0, 512, 1536};
    Camera c;
    c.x = x;
    c.y = y;
    c.z = z;
    c.yaw = kYaw[face % 6];
    c.pitch = kPitch[face % 6];
    c.fine_sky = true;
    // (wide: the focal length in the picture's 240ths across and 200ths down, both its half)
    c.focal = 100.0f;
    c.center_y = 100.0f;
    c.far_depth = far_depth;
    c.far_distance = std::max(far_depth, 8192.0f) * 1.5f;
    return c;
}

ScreenProjection::ScreenProjection(const Camera& cam, const Framebuffer& fb) {
    // (the view matrix and projection of Renderer::begin and draw_polygon)
    const float s0 = std::sin(cam.pitch * kAngle), c0 = std::cos(cam.pitch * kAngle);
    const float s1 = std::sin(cam.yaw * kAngle), c1 = std::cos(cam.yaw * kAngle);
    const float s2 = std::sin(cam.roll * kAngle), c2 = std::cos(cam.roll * kAngle);
    const float t = s1 * s0, u = c1 * s0;
    view_.m[0][0] = c2 * c1 - t * s2;    view_.m[0][1] = s2 * c0; view_.m[0][2] = u * s2 + s1 * c2;
    view_.m[1][0] = -(c2 * t + c1 * s2); view_.m[1][1] = c2 * c0; view_.m[1][2] = u * c2 - s1 * s2;
    view_.m[2][0] = -(c0 * s1);          view_.m[2][1] = -s0;     view_.m[2][2] = c1 * c0;
    ex_ = cam.x;
    ey_ = cam.y;
    ez_ = cam.z;
    const float scale = float(fb.height()) / 200.0f;
    cx_ = float(fb.width()) * 0.5f + cam.shift_x * fb.unit_x();
    cy_ = cam.center_y * scale;
    fx_ = cam.focal * fb.unit_x();
    fy_ = cam.focal * scale;
}

bool ScreenProjection::operator()(float x, float y, float z, float& sx, float& sy, float& iz) const {
    float cx, cy, cz;
    apply(view_, x - ex_, y - ey_, z - ez_, cx, cy, cz);
    if (cz > -kNear) return false;
    iz = 1.0f / (128.0f - cz);
    sx = cx_ - cx * fx_ * iz;
    sy = cy_ - cy * fy_ * iz;
    return true;
}

void ScreenProjection::to_camera(float x, float y, float z, float& cx, float& cy, float& cz) const { apply(view_, x - ex_, y - ey_, z - ez_, cx, cy, cz); }

void ScreenProjection::to_screen(float cx, float cy, float cz, float& sx, float& sy, float& iz) const {
    iz = 1.0f / (128.0f - cz);
    sx = cx_ - cx * fx_ * iz;
    sy = cy_ - cy * fy_ * iz;
}

float ScreenProjection::near_plane() { return kNear; }

const float* Renderer::depths() const {
    return fb_ && depth_.size() >= size_t(fb_->width()) * size_t(fb_->height()) ? depth_.data() : nullptr;
}

float Renderer::depth_at(int x, int y) const {
    if (!fb_ || x < 0 || y < 0 || x >= fb_->width() || y >= fb_->height() || depth_.size() < size_t(fb_->width()) * size_t(fb_->height())) return 0.0f;
    return std::fabs(depth_[size_t(y) * size_t(fb_->width()) + size_t(x)]);
}

} // namespace scr
