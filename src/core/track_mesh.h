#pragma once
// (ours) The track's placements as one list of triangles for the hardware renderer, which keeps
// it on the graphics card and does there what Renderer::draw_model_into and draw_polygon do on
// the CPU: transforming, facing the eye, the edges moved out, the painted lines widened. Made
// once (again when the track's edits change). What cannot be done that way stays with the
// CPU: translucent faces (drawn far to near), animated parts, cars. Panes of glass (the darkening
// faces) are kept apart, for the hardware renderer to blend over the finished picture.

#include "core/track.h"

#include <cstdint>
#include <vector>

namespace scr {

struct TrackMesh {
    // Per triangle, kTriTexels texels of four floats (p: from the part's origin, world axes; a, b,
    // c: the corners, whole numbers as floats):
    //   0  a.xyz, a.u        1  b.xyz, a.v        2  c.xyz, b.u
    //   3  b.v, c.u, c.v, bits (kMode.. below)
    //   4  the face's normal (world), the part's number
    //   5  material, draw lists, the placement's animation word, frames
    //   6  depth bias (Model::draw_class), the height of a flat ground piece (1e30: not one),
    //      flat colour, the frame (material types 10 and 11) or -1
    //   7  a painted line's fourth corner, 1 if there is one
    // Texture coordinates in texels.
    static constexpr int kTriTexels = 8;
    // Per part, kPartTexels: its origin (world; whole numbers), then its rotation's columns.
    static constexpr int kPartTexels = 4;
    enum Bits : int {
        kMode = 7,           // detail::FillMode
        kClampUv = 8,
        kSealBehind = 16,
        kTexels = 32,
        kSealShift = 6,      // three bits: Tri::sealed
        kSealEdges = 512,    // Pose::seal_edges
        kStrip = 1024,       // Face::strip
        kFolded = 2048,      // facing by the triangle's own side
        kPureDepth = 4096,   // Fill::cap_iz
        kRoad = 8192,        // (ours) the road and its painted lines, facing up: the motion blur's
        kSheltered = 16384,  // (ours) in a tunnel or the like (Placement::reflection): no sun
        kUpLit = 32768,      // (ours) Face::up_lit: lit as its upper side, whichever side is seen
        kRgbFlat = 65536,    // (ours) a flat face's colour is red << 16 | green << 8 | blue, not the palette's (the floodlights' rig)
        kGlow = 131072,      // (ours) unlit, at full brightness, and glowing (bloom): a floodlight's disc
    };
    std::vector<float> tris, parts;
    struct Range {
        uint32_t first = 0, count = 0;  // triangles
    };
    // (ours) The panes of glass (pane_face), as tris; not among them, so that nothing takes them for solid.
    std::vector<float> panes;
    std::vector<Range> pane_ranges;  // per placement
    size_t pane_count() const { return panes.size() / (size_t(kTriTexels) * 4); }
    std::vector<Range> ranges;      // per placement
    std::vector<uint8_t> left;      // per placement: something of it is left to the CPU
    std::vector<uint32_t> left_list;  // those placements
    uint64_t serial = 0;            // a new one each time
    // (ours) The light cones' lamps (light_cone_face), kConeFloats each: the middle of the cone's
    // top edge (world), the way across the cone's face (its normal) and the way along that edge
    // (world, unit). For the hardware renderer's lamps in place of the cones.
    static constexpr int kConeFloats = 9;
    std::vector<float> cones;
    // (ours) The floodlights (core/flood_lights.h), kFloodFloats each: where (world), the way they
    // shine (unit), colour (0-255), strength, cone (degrees), row, disc width; and their rig's
    // triangles, at the end, drawn whatever is in view.
    static constexpr int kFloodFloats = 13;
    std::vector<float> floods;
    Range rig;
    size_t tri_count() const { return tris.size() / (size_t(kTriTexels) * 4); }
};

// (ours) A pane of glass: a darkening face (material types 12 and 13) of a part that stays where it is
// placed. They have no texture; the original darkens what is behind them to 60% (build_darken_tables).
// Only MAP5 has any (the box by its start, the windows along its bridges), and nothing else uses the types.
bool pane_face(const Model& m, const Part& part, const Face& f, const Material* mat);
// Whether the face is in the mesh (else, unless it is a pane, the CPU draws it).
bool mesh_face(const Model& m, const Part& part, const Face& f, const Material* mat);
// (ours) A street lamp's light cone: a see-through light face (material type 14) of a part of the
// track's placements that stays where it is placed (MAP4's lamps; not the smoke and the like, which
// are no placements). The hardware renderer, lit, puts a lamp there instead.
bool light_cone_face(const Model& m, const Part& part, const Face& f, const Material* mat);

struct TrackMeshOptions {
    bool pure_depth = false, seal_all = false, weld_joints = true, folded = true, face_lists = true, textures = true, clamp_edges = true;
    bool operator==(const TrackMeshOptions&) const = default;
};
void build_track_mesh(const Track& t, const TrackMeshOptions& o, TrackMesh& mesh);

// A model that moves (a car, an animated object, an obstacle; a placement's animated parts): its triangles in its parts' own
// axes, for the graphics card, which gets where the parts are every frame (SceneObject).
struct ObjectMesh {
    // Per triangle, kTriTexels texels of four floats (a, b, c: the corners, the part's own axes):
    //   0  a.xyz, a.u        1  b.xyz, a.v        2  c.xyz, b.u
    //   3  b.v, c.u, c.v, bits (TrackMesh::Bits)
    //   4  the face's normal, bits 2 (kReflect.. below)
    //   5  material, draw lists, frames, flat colour
    //   6..8  the corners' smooth normals; 9..11 their normals for the glass's reflection
    //   (6.w the part's number)
    static constexpr int kTriTexels = 12;
    enum Bits2 : int {
        kReflect = 3,       // Fill::reflect
        kLining = 4,        // a wheel arch's lining
        kByReflection = 8,  // the frame is Pose::reflection's (material types 10 and 11)
        kEnv = 16,          // texture coordinates from the reflection, every frame
        kOtherSide = 32,    // the back-face test the other way (animated parts)
    };
    std::vector<float> tris;
    // per part: what of a car its bodywork covers (wheels, arch linings, its underside), then the rest
    struct Range {
        uint32_t first = 0, under = 0, count = 0;  // (under: how many of count)
    };
    std::vector<Range> parts;
    bool left = false;    // something is left to the CPU (translucent and darkening faces)
    uint64_t serial = 0;  // a new one each time
    uint64_t check = 0;   // what it was made from (object_check)
};
bool object_face(const Part& part, const Face& f, const Material* mat);
uint64_t object_check(const Model& m);
// animated_only: a track placement's model: only its animated parts (Part::frames; the rest is in the TrackMesh, or left).
void build_object_mesh(const Model& m, const MaterialLibrary* lib, const std::vector<uint8_t>* linings, const TrackMeshOptions& o, ObjectMesh& mesh,
                       bool animated_only = false);

} // namespace scr
