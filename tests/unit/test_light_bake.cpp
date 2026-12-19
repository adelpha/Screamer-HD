#include "testing.h"

#include "core/light_bake.h"

#include <cmath>
#include <filesystem>

using namespace scr;

namespace {

// a triangle of the mesh (core/track_mesh.h's layout), solid, its outside `out`
void add_tri(TrackMesh& m, const float a[3], const float b[3], const float c[3], const float out[3]) {
    float t[TrackMesh::kTriTexels * 4]{};
    for (int i = 0; i < 3; ++i) t[i] = a[i], t[4 + i] = b[i], t[8 + i] = c[i];
    t[15] = 0.0f;  // textured, no other bits
    for (int i = 0; i < 3; ++i) t[16 + i] = -out[i];
    t[19] = 0.0f;   // part 0
    t[20] = -1.0f;  // no material
    m.tris.insert(m.tris.end(), t, t + TrackMesh::kTriTexels * 4);
}

// a square (two triangles) at height y, its outside up (+1) or down (-1)
void add_square(TrackMesh& m, float half, float y, float side) {
    const float up[3] = {0, side, 0};
    const float p0[3] = {-half, y, -half}, p1[3] = {half, y, -half}, p2[3] = {half, y, half}, p3[3] = {-half, y, half};
    add_tri(m, p0, p1, p2, up);
    add_tri(m, p0, p2, p3, up);
}

// the baked texel at world point p on triangle t
const uint16_t* texel_at(const LightBake& b, size_t t, const float p[3]) {
    const float* ch = b.charts.data() + t * LightBake::kChartFloats;
    float u = 0, v = 0;
    for (int i = 0; i < 3; ++i) u += (p[i] - ch[i]) * ch[4 + i], v += (p[i] - ch[i]) * ch[8 + i];
    const int x = int(ch[3]) + int(u), y = int(ch[7]) + int(v);
    return b.texels.data() + (size_t(y) * size_t(b.width) + size_t(x)) * 4;
}

TrackMesh floor_mesh(bool roof) {
    TrackMesh m;
    m.parts.assign(TrackMesh::kPartTexels * 4, 0.0f);
    add_square(m, 2000, 0, 1);
    if (roof) add_square(m, 20000, 1500, -1);
    return m;
}

BakeLamp lamp_over() {
    BakeLamp l{};
    l.c[1] = 600;
    l.a1[0] = 200;
    l.a2[2] = 100;  // (a1 x a2: down)
    l.rgb[0] = l.rgb[1] = l.rgb[2] = 10.0f;
    l.reach = 5000;
    return l;
}

} // namespace

TEST_CASE("light bake: half floats round trip") {
    for (float f : {0.0f, 1.0f, 0.5f, 3.25f, 100.0f, 0.001f}) CHECK(std::abs(half_to_float(float_to_half(f)) - f) <= f * 0.001f + 1e-4f);
}

TEST_CASE("light bake: a lamp lights the floor under it, a roof keeps the sky off") {
    const std::vector<BakeLamp> lamps{lamp_over()};
    LightBake open, covered;
    REQUIRE(bake_lights(floor_mesh(false), lamps, open, 2));
    REQUIRE(bake_lights(floor_mesh(true), lamps, covered, 2));
    REQUIRE(open.charts.size() == 2 * LightBake::kChartFloats);
    // (a point on the floor's first triangle, under the lamp; one on the roof's underside)
    const float below[3] = {100, 0, -300}, above[3] = {0, 1500, 300};
    const uint16_t* o = texel_at(open, 0, below);
    const uint16_t* c = texel_at(covered, 0, below);
    const uint16_t* r = texel_at(covered, 3, above);
    // the lamp's light: about its radiance x its form factor from there (~10 x 0.06)
    CHECK(half_to_float(o[0]) > 0.3f);
    CHECK(half_to_float(o[0]) < 1.5f);
    CHECK(half_to_float(o[3]) > 0.9f);   // the sky, all of it
    CHECK(half_to_float(c[3]) < 0.05f);  // under the roof: none
    // the roof, facing away from the lamp, gets its light off the floor
    CHECK(half_to_float(r[0]) > 0.0005f);
    CHECK(half_to_float(r[0]) < half_to_float(c[0]));
}

TEST_CASE("light bake: kept on disk, read back only by its own key") {
    const std::vector<BakeLamp> lamps{lamp_over()};
    const TrackMesh m = floor_mesh(false);
    LightBake b;
    REQUIRE(bake_lights(m, lamps, b, 2));
    b.key = light_bake_key(m, lamps);
    const auto path = (std::filesystem::temp_directory_path() / "screamer_test_bake.bin").string();
    REQUIRE(save_light_bake(b, path));
    LightBake back;
    REQUIRE(load_light_bake(back, path, b.key));
    CHECK(back.width == b.width);
    CHECK(back.texels == b.texels);
    CHECK(back.charts == b.charts);
    LightBake other;
    CHECK(!load_light_bake(other, path, b.key + 1));
    std::filesystem::remove(path);
}

TEST_CASE("light bake: an animated lamp's light goes in its own patches, not the lightmap") {
    const TrackMesh m = floor_mesh(false);
    BakeLamp a = lamp_over();
    a.anim = 0;
    LightBake still, anim;
    REQUIRE(bake_lights(m, {lamp_over()}, still, 2));
    REQUIRE(bake_lights(m, {a}, anim, 2));
    const float below[3] = {100, 0, -300};
    const float lit = half_to_float(texel_at(still, 0, below)[0]);
    REQUIRE(lit > 0.3f);
    CHECK(half_to_float(texel_at(anim, 0, below)[0]) < 0.001f);  // (the lightmap: the sky only)
    // the floor's triangles have a patch each of lamp 0, its light per colour 1 of the lamp
    REQUIRE(anim.patch_index.size() == 2 * 2);
    REQUIRE(anim.patch_index[1] == 1);
    const int32_t* e = anim.patch_list.data() + size_t(anim.patch_index[0]) * 4;
    CHECK(e[0] == 0);
    const float* ch = anim.charts.data();
    float u = 0, v = 0;
    for (int i = 0; i < 3; ++i) u += (below[i] - ch[i]) * ch[4 + i], v += (below[i] - ch[i]) * ch[8 + i];
    const size_t x = size_t(e[1] + int(u)), y = size_t(e[2] + int(v));
    const float p = half_to_float(anim.patch_texels[y * size_t(anim.patch_width) + x]) * a.rgb[0];
    CHECK(std::abs(p - lit) < lit * 0.05f);
    // kept on disk with them
    anim.key = light_bake_key(m, {a});
    CHECK(anim.key != light_bake_key(m, {lamp_over()}));
    const auto path = (std::filesystem::temp_directory_path() / "screamer_test_bake_patches.bin").string();
    REQUIRE(save_light_bake(anim, path));
    LightBake back;
    REQUIRE(load_light_bake(back, path, anim.key));
    CHECK(back.patch_texels == anim.patch_texels);
    CHECK(back.patch_index == anim.patch_index);
    CHECK(back.patch_list == anim.patch_list);
    std::filesystem::remove(path);
}

TEST_CASE("light bake: of a live lamp only the light off what it lights is kept") {
    const TrackMesh m = floor_mesh(true);
    BakeLamp l = lamp_over();
    LightBake baked, live;
    REQUIRE(bake_lights(m, {l}, baked, 2));
    l.live = true;
    REQUIRE(bake_lights(m, {l}, live, 2));
    CHECK(light_bake_key(m, {l}) != light_bake_key(m, {lamp_over()}));
    const float below[3] = {100, 0, -300}, above[3] = {0, 1500, 300};
    const float floor_baked = half_to_float(texel_at(baked, 0, below)[0]), floor_live = half_to_float(texel_at(live, 0, below)[0]);
    const float roof_baked = half_to_float(texel_at(baked, 3, above)[0]), roof_live = half_to_float(texel_at(live, 3, above)[0]);
    CHECK(floor_baked > 0.3f);
    CHECK(floor_live < floor_baked * 0.1f);  // (its own light: the renderer's)
    CHECK(roof_baked > 0.0005f);             // (off the floor: the same)
    CHECK(std::abs(roof_live - roof_baked) < roof_baked * 0.25f);
}
