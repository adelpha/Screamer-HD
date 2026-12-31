#pragma once
// The hardware renderer: fills the triangles the software renderer's geometry stage makes
// (core/render3d.h, SceneSink) on the graphics card, in full colour, into a texture the size of
// the picture. The presenter lays the software-drawn HUD over it (Framebuffer layer mode).
//
// What the CPU filler does per pixel is done per fragment: the same screen-space interpolation
// of 1/z and texel/z, depth biases, edge sealing, the view-distance dither and the sky panorama.
// The palette's colours are looked up when the textures are made; the translucent and darkening
// materials (palette tables in the original) become a per-channel multiply-add fitted to the
// tables and done by the blender (dual-source blending).

#include "core/render3d.h"
#include "video/gl_api.h"
#include "video/presenter.h"

#include <memory>

namespace scr {
class TexturePack;
struct TintTable;
}

namespace scr::video {

class GlScene final : public SceneSink {
public:
    GlScene();
    ~GlScene() override;
    bool init();
    void draw_scene(const SceneFrame& frame) override;
    // The track's textures made and uploaded now (a fraction of a second), not at its first frame.
    void prepare(const Track& track) override;
    bool takes_mesh() const override;
    bool takes_objects() const override;
    bool casts_shadows() const override;
    uint64_t glass_points(std::vector<std::array<float, 6>>& out) override;
    int probe_room() const override;
    float room_in_front(const std::array<float, 6>& at, float most) const override;
    void begin_probes(int n, const std::vector<int>& of) override;
    void store_probe(int i, const std::array<float, 6>& at) override;
    void end_probes() override;
    void set_glass(bool on) override;
    void set_headlight_reach(float reach) override;
    void set_headlight_shadows(int whose, int quality) override;
    void set_flood_car_shadows(int lights) override;
    void set_flood_frame(std::shared_ptr<const FloodFrame> frame) override;
    void set_live_screen(int material, bool into) override;
    bool read_live_screen(std::vector<uint8_t>& rgba, int& w, int& h) override;
    void set_motion_blur(float strength, double time) override;
    void set_road_sheen(float strength) override;
    void set_sun_disc(float strength) override;
    void set_rain(float strength, bool lens, bool wipers, bool sheltered, const std::vector<std::array<float, 3>>& cars) override;
    void set_moon(bool on) override;
    void set_brake_glow(float strength) override;
    void set_headlight_flares(float strength) override;
    void set_bloom(float strength) override;
    void set_ssao(const SsaoSettings& s) override;
    void set_self_shadow(float offset) override;
    void set_fresnel(float head_on, float glancing) override;
    void set_lighting(float strength, bool lamps_only) override;
    void set_ambient(const float rgb[3]) override;
    void set_bake(const std::string& dir, bool wait) override;
    int bake_progress() const override;
    void bake_give_way(bool on) override;
    bool draw_cube(const SceneFrame& f, const Camera* cams) override;
    // FILTER, ANISO, AA and FADE (Quality), from the next scene on.
    void set_quality(const Quality& q);
    // Replacement textures (null: none); the track's textures are made again when they change.
    void set_textures(std::shared_ptr<const TexturePack> pack);
    // The colours of the player's car's tint layers (applied at the next scene, a few ms).
    void set_tints(const TintTable& tints);
    // The next draw_scene()s go into this face (0..5) of the reflections' cube, -1 the picture.
    void set_cube_face(int face) override;
    void set_cube_halves(bool on) override;
    GLuint cube_texture() const;  // (2D array, 6 layers; 0: none yet)
    void set_sun(float x, float y, float z, float strength, const float rgb[3]) override;
    bool read_cube_face(int face, std::vector<uint8_t>& rgba, int& w, int& h) override;
    // The last scene drawn (RGBA, width x height, top row first), or 0.
    GLuint texture() const;
    int width() const;
    int height() const;

private:
    void draw_picture(const SceneFrame& frame);
    struct Impl;
    std::unique_ptr<Impl> d_;
};

} // namespace scr::video
