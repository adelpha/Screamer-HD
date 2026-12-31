#pragma once
// Software renderer for the decoded tracks and objects. It does not imitate the
// original's column-based fillers: it draws perspective-correct textured polygons with a
// depth buffer into a Framebuffer of any size, using the original's palette indices.
//
// Coordinate conventions follow the game: y up, angles in 2048 steps per turn, camera
// angles (pitch, yaw, roll) as in camera_build_matrices. The projection matches the original's PERSP01.TAB at 320x200:
// screen = centre + 128 * camera_xy / (128 + depth), scaled with the output height.
//
// Material types (g_material_handlers, four handlers per type):
//   0-2   mat0_draw   textured
//   3-7   mat3_draw   textured, texel 0 transparent
//   8-9   mat8_draw   flat fill with the face's colour (face +0x02)
//   10-11 mat10_draw  textured (separate span filler in the original)
//   12-13 mat12_draw  flat darken: new = darken[old] (build_darken_tables, x0.6)
//   14-15 mat14_draw  translucent: new = shade_table[texel * 256 + old] (MAPn.SMG)

#include "core/flood_lights.h"
#include "core/framebuffer.h"
#include "core/render3d_fill.h"
#include "core/track.h"

#include <array>
#include <map>
#include <unordered_map>
#include <memory>
#include <utility>
#include <vector>

namespace scr {

struct FloodFrame;  // (core/texture_pack.h)

struct Camera {
    float x = 0, y = 0, z = 0;
    float yaw = 0, pitch = 0, roll = 0;  // game angle units (0..2048)
    bool fine_sky = false;                // the panorama follows the yaw exactly (ours), not by whole columns
    float focal = 128.0f;                 // at 200 lines; scaled with the output height
    float center_y = 130.0f;              // projection centre row at 200 lines (g_render_camera:
                                          // x 160, y 130 for the 320x200 race view)
    float shift_x = 0.0f;                 // (ours) the projection centre this far right of the middle, in the units of
                                          // focal across (a view cut out of a larger one: the live screens)
    float far_distance = 300000.0f;
    float far_depth = 1e30f;  // view distance: nothing further away (camera depth) is drawn
    float fade_depth = 1e30f; // from here to far_depth, pixels fade out in an ordered dither (ours)
};

struct RenderStats {
    int objects = 0;
    int faces = 0;
};

struct Mat3 {
    float m[3][3];
};

// Scroll state of an object's environment-mapped glass (instance +0x24..+0x38 in the game):
// the object's movement, turned into camera space, accumulates into a texture offset.
// Object space -> world for a placed object, as the renderer turns it (the yaw negated).
Mat3 placement_rotation(float ax, float ay, float az);

// Where world points land in fb as Renderer draws them with cam: pixel position and 1/depth
// (the depth buffer's measure). False when the point lies behind the near plane.
class ScreenProjection {
public:
    ScreenProjection(const Camera& cam, const Framebuffer& fb);
    bool operator()(float x, float y, float z, float& sx, float& sy, float& iz) const;
    // The same in two steps, for cutting a polygon at the near plane: world -> camera space
    // (in front when cz <= -near_plane()), then camera space -> the picture.
    void to_camera(float x, float y, float z, float& cx, float& cy, float& cz) const;
    void to_screen(float cx, float cy, float cz, float& sx, float& sy, float& iz) const;
    static float near_plane();

private:
    Mat3 view_{};
    float ex_, ey_, ez_, cx_, cy_, fx_, fy_;
};
inline bool project_point(const Camera& cam, const Framebuffer& fb, float x, float y, float z, float& sx, float& sy, float& iz) {
    return ScreenProjection(cam, fb)(x, y, z, sx, sy, iz);
}

// World -> camera space for the camera: c = M * (v - eye); the camera looks down -z, camera +x
// is screen left, +y screen up (Renderer::begin).
Mat3 view_matrix(const Camera& cam);

// (ours) The reflections' cube: six cameras at a point, 90 degrees across each way, for a
// picture 5/6 as wide as high with Framebuffer::wide set (kCubeFaceW x kCubeFaceH, or any of that
// shape). The hardware renderer finds a direction's face and texel with their view matrices.
constexpr int kCubeFaceW = 160, kCubeFaceH = 192;
Camera cube_face_camera(float x, float y, float z, int face, float far_depth);

struct EnvScroll {
    float acc[3]{};
    int prev[3]{};
    bool started = false;
};

// (ours) A car's pictures fading from one to the next (drawing only; the hardware renderer, textures with
// _bloom maps: AUTO06's thruster): the animation words (their bits 13..15) it fades between. A change
// back turns the fade round; one to a third picture waits for the end of it (twice as fast then), so that
// the picture never jumps.
struct PictureFade {
    static constexpr double kSeconds = 0.5;
    int from = 0, to = 0;  // the words' bits 13..15
    double shown = 1.0;    // how much of `to` shows
    double at = 0.0;
    bool started = false;
    // the word at a time (seconds, of the game's steps); the same time again changes nothing
    void advance(int32_t animation, double seconds) {
        const int want = (animation >> 13) & 7;
        const double dt = seconds - at;
        at = seconds;
        // (the first time, after a jump, or another paint scheme: as it is)
        if (!started || dt < 0.0 || dt > kSeconds || ((want ^ to) & 4) != 0) {
            started = true;
            from = to = want;
            shown = 1.0;
            return;
        }
        if (want != to && shown >= 1.0) from = to, to = want, shown = 0.0;
        else if (want != to && want == from) from = to, to = want, shown = 1.0 - shown;
        shown = shown + dt / kSeconds * (want == to ? 1.0 : 2.0);
        if (shown > 1.0) shown = 1.0;
    }
    // for the object's flags (SceneFrame::object_parts): 0 when nothing fades
    int flags() const { return shown >= 1.0 ? 0 : 2 | from << 2 | to << 5 | int(shown * 255.0 + 0.5) << 8; }
};

// An object placed in the world: position and angles (x = pitch, y = yaw, z = roll).
struct Pose {
    float x = 0, y = 0, z = 0;
    float ax = 0, ay = 0, az = 0;
    // Object animation word (instance +0x20, placement +0x20): a texture phase in bits 2-15,
    // or negative (track placements) to follow the global animation counter. Cars use 0x8000
    // for the second paint scheme (CarData.animation), 0x4000 and 0x2000 for game state.
    int32_t animation = -1;
    // Instance +0x3c (car_sync_render_object: surface_render_flag, opponents: render_flags,
    // placements: record +0x3c): picks the frame of material types 10/11, the car windows'
    // reflections (frames * value >> 16): 0 open sky, 0x8000 / 0xff00 tunnels and the like.
    int32_t reflection = 0;
    // (ours) The player's car: drawn with its tinted paint, where the hardware renderer has it
    // (core/texture_pack.h, tint layers); the software renderer ignores it.
    bool paint = false;
    // object_transform_float: parts flagged 0x2000 get reflection UVs every frame for their
    // type 10/11 faces (the car glass). env keeps the scroll between frames; env_rate is how fast
    // movement scrolls it (0.002 on the road, 0.03 off it, set by car_apply_surface; 0.008
    // until the first car_apply_surface).
    EnvScroll* env = nullptr;
    float env_rate = 0.008f;
    const PictureFade* fade = nullptr;  // (ours) its pictures fading (null: not)
    // Drawn as if this many units nearer the camera in the depth test (negative: further). The original sorts
    // whole objects and never depth-tests, so a car's shadow (a flat quad tilted with the car)
    // always lies on the road; a bias keeps it from sinking into slopes here.
    float depth_bias = 0;
    // depth_bias only decides whether the model's pixels are drawn; what is drawn later is
    // tested against the model's real depth (obstacles: over the ground they stand in at any
    // angle, yet behind a car that is in front of them).
    bool bias_test_only = false;
    // Turned to face the camera whatever its angles (the tyre smoke: ours; the original's
    // puffs keep the angles they were made with and look thin from the side).
    bool billboard = false;
    // Per-part placements for this frame (cars: lean, suspension, steering, wheel roll), by
    // part index; parts beyond the end or without flags keep the file's.
    const std::vector<PartPose>* parts = nullptr;
    // Road pieces (track placements of slot 0): they meet edge to edge but are transformed
    // separately, and the hairline cracks between them would show the sky; their polygons
    // reach a third of an original pixel past their edges.
    bool seal_edges = false;
    // A car (an instance with part poses: object_compute_depth picks its detail levels, at
    // 4000 and 7000 units; other objects change at 12000 and 16000).
    bool dynamic = false;
    // Vertices drawn a little away from the model's (Track::welds), or null.
    const std::vector<VertexShift>* shifts = nullptr;
    // (the hardware renderer's soft shadows) not drawn, only its shadow is.
    bool shadow_only = false;
    // (ours) A car's headlights: as its model has them (the night track's cars have beams: on), or
    // switched on or off. On without beams only where the headlights are lights (set_headlights).
    enum class Headlights : uint8_t { Model, On, Off };
    Headlights headlights = Headlights::Model;
    bool lights_only = false;  // nothing of the car but what its headlights light (from its own seat)
};

// The flat ground pieces of the scenery are tested and written as if this much further away,
// so the road and its verges, drawn after them in the original, stay on top where the
// ground pokes up through them.
constexpr float kFlatGroundBias = 4096.0f;
// (ours) By depth alone (Renderer::set_pure_depth) they are only this much further away: many lie
// at exactly the road's height and reach under its edge, where neither would be in front.
constexpr float kPureFlatGroundBias = 16.0f;
// Car wheels (Part::wheel) are tested as if this much nearer.
constexpr float kWheelBias = 64.0f;
// (ours) a car's bodywork by depth: each part this much nearer for each other part whose centre is
// further from the eye (the original's order of the parts, where their faces meet)
constexpr float kCarPartOrderBias = 32.0f;
// The road's painted lines, where they are widened to a pixel, likewise: over the road beside them.
constexpr float kStripBias = 32.0f;
constexpr float kStripWiden = 3.0f;  // and to at most this many times their real width

// Material frame shown by cell_begin + mat*_draw: frames * phase >> 14, where the phase is
// animation >> 2, or the low 14 bits of the global animation counter for animation < 0.
constexpr int material_frame(int frames, int32_t animation, int32_t anim_counter) {
    const int32_t phase = animation >= 0 ? (animation >> 2) & 0x3fff : anim_counter & 0x3fff;
    return int((int64_t(frames) * phase) >> 14);
}

class WorkerPool;
struct TrackMesh;

// (ours) The hardware renderer's SSAO: the track darkened where what is round it hides it.
struct SsaoSettings {
    bool on = false;
    float radius = 400.0f;      // how far round each point is looked at (world units)
    float strength = 0.8f;      // how much it darkens (0..1)
    float power = 1.0f;         // the occlusion to this power: higher, darker in the corners
    float bias = 12.0f;         // what is less than this nearer does not count (world units): no self-shadowing on flat ground
    float reach = 70000.0f;     // none past this distance (faded out from 60% of it)
    float keep_bright = 0.8f;   // how much the bright pixels (lamps, lit windows) are spared (0..1)
    int samples = 16;           // per pixel (4..64)
    bool show = false;          // the occlusion alone, in grey: for tuning
    bool operator==(const SsaoSettings&) const = default;
};

// The hardware renderer: with a SceneSink set, finish() hands it the frame's triangles (screen
// space, as the pixel filler would get them) instead of filling pixels. The batches come in
// drawing order; within a batch the triangles are in drawing order too.
// (tools) Where a Fill comes from (Renderer::set_trace_sources).
struct FillSource {
    int32_t placement = -1;        // the track's placement, -1: not one
    uint16_t part = 0, face = 0;   // of its model
    int32_t list_pos = 0;          // the face's place in the part's draw order for this view
    float part_key = 0;            // where the original's order puts the part in its object (cell_load_objects)
    float bias = 0;                // the pose's depth_bias
};
struct SceneBatch {
    enum Kind : uint8_t {
        Normal,    // depth-tested and written
        Painter,   // a car: its polygons cover each other in their order whatever their depths
                   // (tested against the rest of the scene), its depths written afterwards
        BiasTest,  // Pose::bias_test_only: the bias decides what is drawn, the real depth is written
        Deferred,  // translucent and darkening polygons, far to near: tested, no depth written
        Car,       // a car by plain depth (Renderer::set_car_depth); its wheels and the linings of
                   // their arches (Fill::part 1) as if car_cover further away for its bodywork
    };
    Kind kind;
    const detail::Tri* tris;
    size_t tri_count;
    const detail::Fill* fills;  // Tri::fill indexes these
    const std::array<float, 9>* normals = nullptr;  // (ours) per Tri, its corners' camera-space normals
    const FillSource* sources = nullptr;            // (tools) per Fill, or null
};
// A moving object drawn from its mesh on the graphics card (SceneSink::takes_objects).
struct ObjectMesh;
struct SceneObject {
    const ObjectMesh* mesh;
    uint32_t first_part;  // its first part among SceneFrame::object_parts
    bool car = false;     // a car by plain depth (Renderer::set_car_depth)
    bool in_view = true;
    bool own = false;     // the player's car (it is not in its own reflections)
    bool shadow_only = false;
    bool sheltered = false;  // in a tunnel or the like (Pose::reflection)
    std::array<float, 3> at{};  // where it is, from the camera (world axes)
    float radius = -1;          // of all of it round there; < 0: not known
};
struct SceneFrame {
    const Track* track;
    const Camera* cam;
    int width, height;  // the picture's (Framebuffer)
    bool wide;
    float unit_x;       // Framebuffer::unit_x
    uint8_t sky;        // the sky colour where the track has no background panorama
    bool sky_tilt;      // the panorama turns with the camera's roll
    bool fade;          // the view-distance fade (see detail::FillContext)
    float fade_iz, fade_start, fade_range;
    bool mipmaps;
    float mip_sharpness;
    float car_slack;  // Renderer::set_car_slack (Painter batches)
    float car_cover;  // Renderer::set_car_depth (Car batches)
    const PcxImage* backdrop;  // Renderer::set_backdrop (null: the sky)
    // (SceneSink::takes_mesh) the track's placements, before the batches: the parts of the mesh in view
    const TrackMesh* mesh;
    const std::vector<std::array<int, 2>>* mesh_ranges;  // first triangle, count
    const std::vector<int>* mesh_panes;  // (ours) the panes of glass in view (TrackMesh::panes), far to near
    int32_t anim_counter;
    // (SceneSink::takes_objects) moving objects, drawn after the opaque batches. Per part, kObjectTexels
    // texels of four floats:
    //   0..2  its rotation's columns (world), its origin's x, y, z from the camera
    //   3  depth bias, the animation word, Pose::reflection, flags (1 tinted paint, PictureFade::flags)
    //   4  Fill::ground, the glass's scroll in u      5  in v, the linings' bias, (the sink's) its shadow
    static constexpr int kObjectTexels = 6;
    const std::vector<SceneObject>* objects = nullptr;
    const std::vector<float>* object_parts = nullptr;
    // (ours, Renderer::set_headlights) the cars' headlights, kHeadlightFloats each: where (from
    // the camera, world axes), the way they shine (world, unit), 1 for the player's car's, its object,
    // the lamp painted on the car's nose (from the camera, world axes: where its lens flare is)
    static constexpr int kHeadlightFloats = 11;
    const std::vector<float>* headlights = nullptr;
    std::vector<SceneBatch> batches;
};
class SceneSink {
public:
    virtual ~SceneSink() = default;
    virtual void draw_scene(const SceneFrame& frame) = 0;
    // The track's placements come as a TrackMesh (SceneFrame::mesh) instead of triangles.
    virtual bool takes_mesh() const { return false; }
    // Moving objects come as meshes (SceneFrame::objects) instead of triangles.
    virtual bool takes_objects() const { return false; }
    // Their shadows too (Quality::shadows).
    virtual bool casts_shadows() const { return false; }
    // All six faces of the reflections' cube (cube_face_camera) at once, from the mesh, with the moving
    // objects of the last picture where they were. False: not
    // possible here (then set_cube_face and draw_scene, one by one).
    virtual bool draw_cube(const SceneFrame&, const Camera*) { return false; }
    // Three of them at a time, turn about: for when the next picture is only a few milliseconds away.
    virtual void set_cube_halves(bool) {}
    // What the track needs drawn made ready (while it loads, not at its first frame).
    virtual void prepare(const Track&) {}
    // (ours) The next frames go into a face (0..5) of the reflections' cube (cube_face_camera),
    // -1 the picture again.
    virtual void set_cube_face(int) {}
    // (ours) The sun for the cars' highlights: towards it (world, y up), and how strong (0: none).
    virtual void set_sun(float, float, float, float, const float[3]) {}  // (towards it, how strong, its colour 0-255)
    // (ours, an experiment) Reflections in the scenery's glass (the textures' gloss maps), from probes:
    // cubes of the track, drawn once. glass_points: the middles of the triangles with glass and their
    // ways out, and a number that changes when those do (0: none, or not possible here). Then
    // begin_probes(n) makes room for n, and between begin_probes(0) and end_probes a draw_cube and a
    // store_probe draw one.
    // (kWindowProbes: the most the textures' windows may take; the rest are only for panes one looks through)
    static constexpr int kGlassProbes = 184, kWindowProbes = 128;
    virtual uint64_t glass_points(std::vector<std::array<float, 6>>&) { return 0; }
    // How many of those, the last ones, are of panes one looks through (TrackMesh::panes).
    virtual size_t glass_panes() const { return 0; }
    virtual void begin_probes(int) {}
    virtual void store_probe(int, const std::array<float, 6>& /* where, the way it looks out */) {}
    virtual void end_probes() {}
    // How many probes there is room for on this card (at most kGlassProbes), and from which on they are the
    // fine ones near the camera (GlassStream; first < 0: none), for windows up to `to` away.
    virtual int probe_room() const { return kGlassProbes; }
    virtual void set_fine_probes(int /* first */, float /* from */, float /* to */) {}
    virtual void set_glass(bool) {}
    // (ours) how far the cars' headlights reach (--headlight-reach)
    virtual void set_headlight_reach(float) {}
    // (ours) whose headlights cast shadows: 0 none's, 1 the player's car's, 2 and 3 also the nearest 2 and 4
    // other cars', 4 all; quality 0 .. 2 (--headlight-shadows, --headlight-shadow-quality)
    virtual void set_headlight_shadows(int, int) {}
    // (ours) the cars' shadows from the floodlights: from how many of the rows of lights on each car at most (0: none;
    // --flood-car-shadows)
    virtual void set_flood_car_shadows(int) {}
    // (ours) the picture of the floodlights' rig (TexturePack::load_flood_frame; null: none): the two
    // materials after the track's own
    virtual void set_flood_frame(std::shared_ptr<const FloodFrame>) {}
    // (ours) A live screen in the scenery: the faces of the track's material number `material` (-1:
    // none) show a picture of the race instead of their texture. into: the next draw_scene()s draw
    // that picture (from the screen's own camera, into a picture of their own), not the view.
    virtual void set_live_screen(int /* material */, bool /* into */) {}
    // (testing) the live screen's last picture: RGBA, top row first
    virtual bool read_live_screen(std::vector<uint8_t>&, int&, int&) { return false; }
    // (ours) Motion blur of the road and its painted lines as the camera moves: strength 0 off, 1 as
    // a 60th of a second's movement; time: the picture's time in seconds (headless: by frame).
    virtual void set_motion_blur(float /* strength */, double /* time */) {}
    // (ours) The sun's soft sheen on the road and its painted lines (seen towards the sun): 0 off.
    virtual void set_road_sheen(float /* strength */) {}
    // (ours) The sun drawn in the sky where set_sun puts it: a disc and a soft halo; 0 off.
    virtual void set_sun_disc(float /* strength */) {}
    // (ours) Rain: 0 none, 1 the usual. Falling drops, a grey sky with the sun behind it, a wet road that
    // reflects, haze, splashes, and spray behind the cars (where they are: world, on the ground).
    // lens: drops on the glass in front of the camera; sheltered: the player is in a tunnel (fewer of those).
    virtual void set_rain(float /* strength */, bool /* lens */, bool /* wipers */, bool /* sheltered */, const std::vector<std::array<float, 3>>& /* cars */) {}
    // (ours) The sun is a moon (the night track): drawn as a picture (moon.png) with a faint white
    // glow, and no lens flare.
    virtual void set_moon(bool /* on */) {}
    // (ours) A glow about the cars' brake lights while they brake and the headlights marked in _glow maps: 0 off.
    virtual void set_brake_glow(float /* strength */) {}
    // (ours) Lens flares about the cars' headlights (SceneFrame::headlights) that face the camera: 0 off.
    virtual void set_headlight_flares(float /* strength */) {}
    // (ours) How strong the glow about the textures' glow maps (_bloom) is (0: none).
    virtual void set_bloom(float /* strength */) {}
    // (ours) Screen-space ambient occlusion over the track (SsaoSettings).
    virtual void set_ssao(const SsaoSettings& /* settings */) {}
    // (ours) --self-shadow: the cars in their own shadows, tested from offset units off their surface (0: not)
    virtual void set_self_shadow(float /* offset */) {}
    // (ours) --fresnel: the paint's reflection head on (times its amount) and at the most glancing angle
    virtual void set_fresnel(float /* head_on */, float /* glancing */) {}
    // (ours) Lighting: the sun (by each face's angle to it, with the track's own shadows), the sky,
    // and lamps where the emission maps glow; the original's painted shadow faces go. 0 off.
    // lamps_only (to look at): only the lamps' light, on grey.
    virtual void set_lighting(float /* strength */, bool /* lamps_only */) {}
    // (ours) The lighting's light from all round (sky and ground) times this colour (1 1 1: as it is;
    // the night track's darker and bluer).
    virtual void set_ambient(const float /* rgb */[3]) {}
    // (ours) The lighting's baked light (core/light_bake.h): kept in dir ("": not kept); wait: made
    // at once, before the frame that needs it (else on a thread, the live lamps until it is done).
    virtual void set_bake(const std::string& /* dir */, bool /* wait */) {}
    // (ours) How far the bake under way on its thread is (0..1000; -1: none); give_way: two of the
    // computer's threads left to the game (as while racing), else all of them (the loading screen).
    virtual int bake_progress() const { return -1; }
    virtual void bake_give_way(bool /* on */) {}
    // (testing) a face of the cube as drawn: RGBA, top row first
    virtual bool read_cube_face(int, std::vector<uint8_t>&, int&, int&) { return false; }
};

// Objects and parts whose bounding sphere lies wholly outside the view are skipped. The draw
// calls only note what to draw; flush_geometry() (or finish()) then transforms, clips and
// projects everything on all CPU cores, and finish() fills the pixels, each core taking bands
// of rows (render3d_fill.h). Every pixel sees the polygons in the order they were drawn, so
// the picture does not depend on the number of threads.
class Renderer {
public:
    Renderer();
    ~Renderer();
    Renderer(Renderer&&) noexcept;
    Renderer& operator=(Renderer&&) noexcept;

    void set_textures(bool on) { textures_ = on; }
    // The original's distant versions of objects (off: always the full detail).
    void set_lod(bool on) { lod_ = on; }
    // (ours) Depth alone decides what covers what on the track (with Track::depth_objects); off:
    // the pieces the original draws early count as further away.
    void set_pure_depth(bool on) { pure_depth_ = on; }
    // Squeezed textures drawn from their smaller versions (Track::mips; ours). sharpness: a
    // version is used once a pixel covers 1 / sharpness of its texels (1: only when a whole
    // texel would be skipped; 2: as soon as texels are smaller than pixels).
    // Polygons that show a piece of a texture (no repeats) keep to it at their edges; off: the
    // texel coordinates wrap there, which lets rows from the far side of the texture show as
    // specks along the edges of road pieces (how this renderer drew before).
    void set_clamp_edges(bool on) { clamp_edges_ = on; }
    // Road pieces reach past every edge of every face (how this renderer drew before) instead
    // of only the edges a face shares with no other face of its part. Past shared edges the
    // faces paint over their neighbours, which eats thin faces such as the painted lines.
    void set_seal_all_edges(bool on) { seal_all_edges_ = on; }
    // The track's placements drawn with the corners of neighbouring road pieces moved together
    // (Track::welds); off: where the file puts them, with the lines stepping at the joints.
    void set_weld_joints(bool on) { weld_joints_ = on; }
    // The sky panorama turns with the camera's roll like the rest of the scene (ours); off: it
    // stays level whatever the roll, as it was drawn before.
    void set_sky_tilt(bool on) { sky_tilt_ = on; }
    // Only the faces in a part's draw order for the viewing direction are drawn, as in the
    // original (Face::lists); off: every face that faces the eye.
    void set_face_lists(bool on) { face_lists_ = on; }
    // Faces that are not flat (Face::folded) are tested for facing the eye half by half, so
    // the half that does is drawn (ours); off: the whole face by its one normal, as the
    // original, which leaves a hole where such a face is skipped.
    void set_folded_faces(bool on) { folded_faces_ = on; }
    // A car's parts cover its earlier parts (the original's order: far to near, the wheels
    // first) only where they are less than this many units behind them; elsewhere the depth
    // decides (ours: parts sorted nearer, such as spoiler supports, drew over the wing). The
    // faces within a part keep the original's order. 1e30: the original's order everywhere.
    void set_car_slack(float units) { car_slack_ = units; }
    // A car part's cards (Face::card) are drawn after the part's other faces and covered by
    // them only where behind them (ours); off: in the original's face order.
    void set_car_cards(bool on) { car_cards_ = on; }
    float car_slack() const { return car_slack_; }
    // (ours) Cars by plain depth, like everything else, the wheels as if so much nearer (the hub discs
    // a little more) and the black linings of their arches so much further; off: in the original's
    // order (set_car_slack). The bodywork covers the wheels and linings that are less than `cover` in
    // front of it (a leaning body goes into its wheels; the original draws the wheels first).
    void set_car_depth(bool on, float wheel_bias = 0.0f, float lining_bias = 0.0f, float cover = 0.0f) {
        car_cover_ = cover;
        car_lining_bias_ = lining_bias;
        car_depth_ = on;
        car_wheel_bias_ = wheel_bias;
    }
    void set_mipmaps(bool on, float sharpness = 1.4f) { mipmaps_ = on; mip_sharpness_ = sharpness; }
    // Threads that fill pixels (<= 0: one per hardware thread, the default).
    void set_threads(int threads);
    // Which build of the pixel filler runs: Auto is the widest the CPU has. All give the same
    // picture; choosing one is for tests and measurements. False if the CPU cannot run it.
    enum class FillPath { Auto, Sse2, Avx2 };
    bool set_fill_path(FillPath path);
    const char* fill_path_name() const;
    // 1/depth of what was drawn at pixel x, y in the last finished frame (0: sky; ours, for
    // telling whether a point is hidden).
    float depth_at(int x, int y) const;
    // The last frame's depths, a row of the picture at a time (as depth_at gives them, signed), or null.
    const float* depths() const;
    WorkerPool* pool() { return pool_.get(); }
    // Skipped frames (a game step that is not shown): begin .. finish do nothing.
    void set_skip(bool skip) { skip_ = skip; }  // the fill threads, for other per-pixel work
    void set_anim_counter(int32_t counter) { anim_counter_ = counter; }  // SimClock::anim_counter()
    // (ours) Animated parts (Part::frames) between two of their frames, at this phase (0..1, as the
    // counter's turn); < 0: the original's, whole frames by the counter.
    void set_anim_phase(float phase) { anim_phase_ = phase; }
    // Where finish() sends the frame instead of filling the Framebuffer (null: fill it here).
    // The Framebuffer passed to begin() then only gives the picture's size and shape.
    void set_sink(SceneSink* sink) { sink_ = sink; }
    // (with a sink) a picture behind the 3D view, stretched over it, in its own palette (the
    // menus' backdrops); for the next finish() only
    void set_backdrop(const PcxImage* b) { backdrop_ = b; }
    SceneSink* sink() const { return sink_; }
    // (tools, with a sink) SceneBatch::sources are filled in.
    void set_trace_sources(bool on) { trace_ = on; }
    // (with a sink that takes it) The placements as a mesh kept on the graphics card; off: as triangles
    // made on the CPU every frame.
    void set_static_mesh(bool on) { static_mesh_ = on; }
    // (ours) The street lamps' see-through light cones (light_cone_face); off where the hardware
    // renderer's lamps light the road instead.
    void set_light_cones(bool on) { light_cones_ = on; }
    // (ours) The cars' headlights as lights (SceneFrame::headlights) in place of their see-through
    // beams (the night track's cars' material type 14 faces), for a sink that lights the scene.
    void set_headlights(bool on) { headlights_on_ = on; }
    // (ours) The floodlights of the track (core/flood_lights.h): their rig is in the mesh, drawn
    // whatever is in view; the mesh is made again when they change.
    // (the picture's size, 0: none; its materials are the two after the track's own)
    void set_flood_lights(const std::vector<FloodLight>& lights, int picture_w = 0, int picture_h = 0) {
        if (lights == floods_ && picture_w == flood_w_ && picture_h == flood_h_) return;
        floods_ = lights;
        flood_w_ = picture_w;
        flood_h_ = picture_h;
        ++floods_version_;
    }
    // Shares the mesh of another renderer (the cube's the main view's).
    void share_mesh(const Renderer& from) {
        mesh_ = from.mesh_;
        mesh_of_ = from.mesh_of_;
        mesh_version_ = from.mesh_version_;
        mesh_options_ = from.mesh_options_;
        mesh_floods_ = from.mesh_floods_;
        floods_ = from.floods_;
        flood_w_ = from.flood_w_;
        flood_h_ = from.flood_h_;
        floods_version_ = from.floods_version_;
        pure_depth_ = from.pure_depth_;
        seal_all_edges_ = from.seal_all_edges_;
        weld_joints_ = from.weld_joints_;
        folded_faces_ = from.folded_faces_;
        face_lists_ = from.face_lists_;
        textures_ = from.textures_;
        clamp_edges_ = from.clamp_edges_;
        static_mesh_ = from.static_mesh_;
        light_cones_ = from.light_cones_;
        headlights_on_ = from.headlights_on_;
    }

    // (ours) The rest of another renderer's settings (cars, mipmaps, detail, the sky's tilt), for
    // drawing what it draws from another camera (copy_draws).
    void copy_settings(const Renderer& from) {
        share_mesh(from);
        lod_ = from.lod_;
        mipmaps_ = from.mipmaps_;
        mip_sharpness_ = from.mip_sharpness_;
        sky_tilt_ = from.sky_tilt_;
        car_slack_ = from.car_slack_;
        car_cards_ = from.car_cards_;
        car_depth_ = from.car_depth_;
        car_wheel_bias_ = from.car_wheel_bias_;
        car_lining_bias_ = from.car_lining_bias_;
        car_cover_ = from.car_cover_;
        anim_counter_ = from.anim_counter_;
        anim_phase_ = from.anim_phase_;
    }
    // (ours) What was drawn since begin() (draw_placements, draw_model; before flush_geometry), drawn
    // into `to` too, which has begun its own frame (a live screen's view of the race). The glass's
    // scroll is left out (its state is the first view's), and a car seen only by its shadow is drawn.
    void copy_draws(Renderer& to) const;

    // Clears, draws the background panorama and every placement of the track.
    // Equivalent to begin() + draw_placements() + finish().
    // The same with a sink that takes the track's mesh, without what is not in it (the reflections).
    // False: no mesh, nothing drawn.
    bool draw_mesh(const Track& track, const Camera& cam, Framebuffer& fb);
    // The reflections' cube round a point, the track to far_depth. False: not possible here.
    bool draw_cube(const Track& track, float x, float y, float z, float far_depth, Framebuffer& fb);
    RenderStats draw_track(const Track& track, const Camera& cam, Framebuffer& fb, uint8_t sky = 0);

    // Lower-level use: begin a frame, draw the track and extra objects (cars), then finish,
    // which draws the translucent polygons back to front.
    // clear_at_finish: the picture is cleared (sky, background) by finish() rather than here,
    // which is quicker; for callers that draw nothing into fb themselves in between.
    void begin(const Track& track, const Camera& cam, Framebuffer& fb, uint8_t sky = 0, bool clear_at_finish = false);
    void draw_placements();
    // Draws `model` (only the parts whose part_mask entry is true, when a mask is given).
    // The drawing itself happens later, on all threads (flush_geometry): the model, the mask
    // and what the pose points to (parts, env) must stay as they are until then, and no two
    // models drawn in a frame may share an EnvScroll.
    void draw_model(const Model& model, const Pose& pose, const std::vector<bool>* part_mask = nullptr);
    // Transforms, clips and projects everything drawn since begin() (finish() does it if the
    // caller has not; apart from it, only for timing the two stages separately).
    void flush_geometry();
    RenderStats finish();

    // The sky/background band, like render_draw_background: panorama row 234 sits on the
    // horizon, the column offset follows the yaw ((0x7ff - yaw) / 2, wrapping at 512).
    static void draw_background(const PcxImage& bck, const Camera& cam, Framebuffer& fb);
    static void draw_background_rows(const PcxImage& bck, const Camera& cam, Framebuffer& fb, int y0, int y1);

private:
    struct ClipVert {
        float x, y, z;  // camera space
        float u, v;     // texels
        float nx = 0, ny = 0, nz = 0;  // (ours) the smooth normal, camera space (Face::smooth; the hardware renderer's)
    };
    struct Deferred {
        uint32_t first, count;  // in deferred_verts_
        const Material* mat;
        uint8_t color;
        int32_t animation, reflection;
        float depth;
        float depth_bias;
    };
    // Clips, projects and queues the polygon's triangles. open_edges: bit i set where the edge
    // from corner i to the next gets the model's edge slack (seal_edges); 0xff: every edge of
    // every triangle, as before the edges were told apart. Bit 6: a strip (Face::strip), kept at
    // least a pixel wide.
    using Scr = detail::Scr;
    using Fill = detail::Fill;  // what a polygon's pixels are filled with
    using Tri = detail::Tri;
    // Clips, projects and queues the polygon's triangles.
    // What drawing produces before the pixels are filled: one set per thread while the
    // placements are drawn, joined in order afterwards.
    struct Geo {
        std::vector<Deferred> deferred;
        std::vector<ClipVert> deferred_verts;
        std::vector<Fill> fills;
        std::vector<Tri> tris;
        std::vector<std::array<float, 9>> tri_normals;  // (with a sink) each Tri's corners' normals (ClipVert::nx ..)
        std::vector<FillSource> sources;  // (trace_) per Fill
        FillSource source;                // and of the polygon being drawn
        std::vector<std::array<int, 2>> tri_rows;  // each triangle's first and last row (for the fill threads to pick theirs)
        std::vector<float> wx, wy, wz;
        std::vector<std::array<int, 2>> env_uv;
        float edge_slack = 0;  // for the polygons of the model being drawn
        // The job's model is a car (Model::car): its polygons come in the original's drawing
        // order and each covers the earlier ones whatever their depths, as in the original,
        // while the rest of the scene is still tested by depth. The filler writes such a
        // polygon's depths negated, which marks the car's own pixels (anything is in front of
        // a negative depth); finish() puts them right when the car is done.
        bool painter = false;
        uint8_t car = 0;              // a car's part being drawn (Fill::reflect): 1 the body, 2 a wheel
    bool paint = false;           // (Pose::paint) the job's model has its tinted paint (Fill::paint)
        uint8_t part = 0;             // (painter) the car's part being drawn (Fill::part)
        bool bias_test_only = false;  // Pose::bias_test_only of the model being drawn
        bool car_by_depth = false;    // a car by plain depth (set_car_depth)
        std::array<float, 3> ground{};  // and the ground under it (Fill::ground)
        bool meshed = false;          // a placement whose mesh_face()s the sink draws
        bool object = false;          // a model whose object_face()s the sink draws
        bool animated = false;        // a placement whose animated parts the sink draws
        std::array<int, 2> env{};     // Renderer::env_scroll
        std::vector<size_t> part_order;
        std::vector<uint16_t> face_seq;  // the faces of the part being drawn, in order
        std::vector<float> part_keys;
        RenderStats stats{};
        void clear();
    };
    struct ModelJob {
        const Model* model;
        Pose pose;
        const std::vector<bool>* part_mask;
        bool object = false;          // its faces that are in the mesh are drawn from there
        std::array<int, 2> env{};     // env_scroll
    };
    void draw_placement_range(Geo& g, size_t i0, size_t i1);
    void draw_model_into(Geo& g, const Model& model, const Pose& pose, const std::vector<bool>* part_mask);
    // The pose's rotation and where a part is: its rotation and its origin from the camera, in world axes.
    Mat3 pose_rotation(const Pose& pose) const;
    void part_frame(const Model& model, const Pose& pose, const Mat3& rot, size_t pi, Mat3& prot, float& ox, float& oy, float& oz) const;
    std::array<int, 2> env_scroll(const Pose& pose) const;
    std::array<float, 3> ground_under(const Pose& pose, const Mat3& rot) const;
    // The model drawn from a mesh (SceneFrame::objects)? Added to this frame's, if so; true: all of it.
    // (animated_only: a placement of the track, its animated parts)
    bool add_object(ModelJob& job, bool animated_only = false);
    Pose placement_pose(size_t i, const Model*& model) const;
    void add_animated_placements();
    void draw_polygon(Geo& g, const ClipVert* poly, size_t count, const Material* mat, uint8_t face_color,
                      int32_t animation, int32_t reflection, float depth_bias, uint8_t open_edges);
    bool sphere_visible(float x, float y, float z, float r) const;
    // Rows y0 .. y1 - 1 before anything is drawn: no depth, the background or the sky colour.
    void clear_rows(int y0, int y1);
    // The panorama column under each framebuffer column (empty: no panorama).
    static void background_columns(const PcxImage& bck, const Camera& cam, const Framebuffer& fb, std::vector<int>& column);
    // depth: null, or the depth buffer (fb's size): only pixels whose depth is still nought are drawn.
    static void draw_background_rows(const PcxImage& bck, const Camera& cam, Framebuffer& fb, int y0, int y1, const int* column, bool tilt,
                                     const float* depth);
    void sky_rows(int y0, int y1);


    const Track* track_ = nullptr;
    const Camera* cam_ = nullptr;
    Framebuffer* fb_ = nullptr;
    Mat3 view_{};
    std::vector<float> depth_;  // 1/z per pixel
    Geo geo_;                          // the translucent polygons of all jobs, and their triangles
    std::vector<Geo> job_geo_;         // what each geometry job produced (the first job_count_ are this frame's)
    size_t job_count_ = 0;
    std::vector<ModelJob> model_jobs_; // draw_model() calls since begin(), in order
    bool placements_pending_ = false;  // draw_placements() was called,
    size_t placements_at_ = 0;         // after this many draw_model() calls
    bool geometry_done_ = false;
    std::vector<int> bg_columns_;  // background_columns() of this frame
    uint8_t sky_ = 0;
    bool clear_at_finish_ = false;
    // view frustum planes in camera space (unit normals, offsets), for sphere_visible
    std::array<std::array<float, 4>, 4> planes_{};
    int plane_count_ = 0;
    std::unique_ptr<WorkerPool> pool_;
    detail::FillRowsFn fill_rows_ = nullptr;  // null: not chosen yet (Auto)
    bool textures_ = true;
    bool lod_ = false;
    bool pure_depth_ = false;
    bool mipmaps_ = false;
    bool clamp_edges_ = true;
    bool seal_all_edges_ = false;
    bool weld_joints_ = true;
    bool sky_tilt_ = true;
    bool face_lists_ = true;
    bool folded_faces_ = true;
    float car_slack_ = 64.0f;
    bool car_cards_ = true;
    bool car_depth_ = false;
    float car_wheel_bias_ = 0.0f, car_lining_bias_ = 0.0f, car_cover_ = 0.0f;
    bool car_lining(const Material& m) const;
    const Track* linings_of_ = nullptr;
    std::vector<uint8_t> linings_;  // per material: car_lining
    float mip_sharpness_ = 1.4f;
    bool skip_ = false;
    bool fade_ = false;            // the view-distance fade is on this frame
    float fade_iz_ = 0;            // 1 / (128 + fade_depth): pixels with a smaller 1/z are in the fade
    float fade_start_ = 0, fade_range_ = 1;
    int32_t anim_counter_ = 0;
    float anim_phase_ = -1.0f;
    SceneSink* sink_ = nullptr;
    bool trace_ = false;
    bool static_mesh_ = true;
    bool light_cones_ = true;
    bool headlights_on_ = false;
    std::vector<float> headlights_;
    // a car model's headlights, from its beams' faces: the part, and per light where it is and the
    // way it shines (the part's own axes)
    struct HeadlightModel {
        int part = -1;
        bool beams = false;  // it has beams (else: where its lamps would be)
        std::vector<std::array<float, 6>> lights;
        std::vector<std::array<float, 3>> lamps;  // each light's lamp, as painted on that part
    };
    std::unordered_map<const Model*, HeadlightModel> headlight_models_;
    const HeadlightModel& headlight_model(const Model& model);
    void find_headlights(const Model& model, HeadlightModel& hm) const;
    void add_headlights(const Model& model, const Pose& pose, const Mat3& rot, size_t object);
    bool painted_lamp(const Part& part, std::array<float, 3>& at) const;
    bool use_mesh_ = false;  // this frame: the placements from mesh_
    std::shared_ptr<TrackMesh> mesh_;
    const Track* mesh_of_ = nullptr;
    uint64_t mesh_version_ = 0;
    std::array<bool, 7> mesh_options_{};
    std::vector<FloodLight> floods_;
    int flood_w_ = 0, flood_h_ = 0;
    uint64_t floods_version_ = 0, mesh_floods_ = 0;
    std::vector<std::array<int, 2>> mesh_ranges_;
    std::vector<int> mesh_panes_;
    std::vector<std::pair<float, int>> pane_order_;
    void add_panes(uint32_t first, uint32_t count);
    void sort_panes();
    std::map<const Model*, std::shared_ptr<ObjectMesh>> object_meshes_;
    std::map<const Model*, std::shared_ptr<ObjectMesh>> animated_meshes_;  // (animated_only)
    struct LeftPlacement {
        uint32_t placement;
        bool animated;  // its animated parts are drawn from a mesh
    };
    std::vector<LeftPlacement> left_;  // (use_mesh_) the placements something of which is worked out here
    const Track* object_meshes_of_ = nullptr;
    uint64_t object_meshes_version_ = 0;
    std::array<bool, 4> object_options_{};
    std::vector<SceneObject> objects_;
    std::vector<float> object_parts_;
    void find_mesh();
    SceneFrame scene_frame() const;
    void mesh_visible();
    const PcxImage* backdrop_ = nullptr;
};

} // namespace scr
