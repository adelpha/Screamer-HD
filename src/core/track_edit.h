#pragma once
// Hand-made fixes to how a track looks (ours): corners of the placed objects moved, kept in a
// text file of their own per track file (e.g. TRACKS/MAP1H.TXT next to CHOICE.DAT), so the
// game's files stay as they are. They only change what is drawn: like the automatic joint
// welding (Track::welds), the moves go into the per-placement vertex shifts the renderer
// applies, while the game's own sums (ground, collisions) keep the file's vertices.
//
// File format, one line per moved corner ('#' starts a comment):
//   track MAP1H 1164                         the track file and its number of placements
//   corner <placement> <x> <y> <z> <dx> <dy> <dz>
// x, y, z: the corner in the object's own axes (whole units, as in the .UNR; every vertex of
// the object's still parts at that spot moves with it); dx, dy, dz: how far it is moved from
// where the file puts it, in world axes. A corner listed here is drawn there instead of where
// the automatic welding would put it.
//
// The pure edits (TRACKS/MAP1H_PURE.TXT; built in: src/core/depth/*.txt) are a second set, used only
// when the track is drawn by depth alone (Renderer::set_pure_depth), on top of the others. They
// may also cut faces up, in this order, and move the new corners (spots as above):
//   split <placement> <part> <face>              every edge halved, joined in the middle: one face
//                                                per corner. The first takes the old one's number.
//   point <placement> <part> <face> <x> <y> <z>  a corner added in the face (object axes); on an
//                                                edge, or joined to every corner
//   hide <placement> <part> <face>               the face not drawn
//   copy <placement> <x> <y> <z>                 the placement once more, so far away (world axes);
//                                                numbered on from the file's, only to be drawn
//   tile <placement>                             its texture goes on where corners are moved (repeated
//                                                or cut off) instead of stretching, or stretches again;
//                                                the ground sheets and cliffs (Model::draw_class) do to begin with
//   turn <placement> <x> <y> <z>                 all of it was turned (axis times thousandths of a degree,
//                                                world axes; the corners' moves say where to): its
//                                                texture turns with it
//   flat <material> <across> <along> <quarters> <n> <x y z>...
//                                                a new piece: a flat over n spots (world axes), seen from
//                                                both sides, the material's texture over it that many times
//                                                across and along (1 1: stretched to fit), turned so many
//                                                quarters; numbered on with the copies, in order

#include "core/framebuffer.h"
#include "core/render3d.h"
#include "core/track.h"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace scr {

struct Born;

struct CornerKey {
    int placement = 0;
    std::array<int, 3> spot{};  // object axes
    auto operator<=>(const CornerKey&) const = default;
};

struct MeshOp {
    enum Kind { Split, Point, Hide, Copy, Tile, Turn, Flat, Slide, Backs };
    Kind kind = Split;
    int placement = 0, part = 0, face = 0;
    std::array<int, 3> at{};
    // Flat: the material (its number in the track's table), the texture's repeats across and
    // along, its quarter turns, the corners (world axes)
    // Backs: every face of the material (its number in the track's table) on the track that stands
    // on the edge of another face with nothing on that face's far edge (a kerb's side along the
    // road, its top behind it) gets a copy there, facing the other way: the kerb closed behind
    // Slide: the texture at a spot (at, object axes) moved by points[0][0], [1] (4096: once across
    // the texture), for the vertices there of one face (part, face; -1: of every face)
    int material = 0;
    std::array<int, 2> tiles{1, 1};
    int quarters = 0;
    std::vector<std::array<int, 3>> points;
    // Flat: each corner's texture spot (kSlideSteps a step), or empty: laid by tiles and quarters
    std::vector<std::array<int, 2>> uvs;
    bool operator==(const MeshOp&) const = default;
};

// The flat a Flat operation makes: its placement (at the middle of its corners) and its model,
// one part, every face twice (a side each way). False when there is nothing to make (fewer than
// three corners apart, all in a line, or too far apart for an object).
bool make_flat(const Track& t, const MeshOp& op, Placement& placement, Model& model);
// The model a placement is (its object, or the flat made for it) before the pure edits' operations.
const Model& base_model(const Track& t, size_t placement);

struct TrackEdits {
    std::string track;    // e.g. "MAP1H"
    size_t placements = 0;
    std::map<CornerKey, std::array<float, 3>> corners;  // world-axis moves
    std::vector<MeshOp> ops;                            // (pure edits only) in order

    // False (and a message) for a malformed file or one made for another track file.
    bool parse(const std::string& text, std::string* error = nullptr);
    std::string serialize() const;
    bool load(const std::string& path, std::string* error = nullptr);  // false also when missing
    bool save(const std::string& path) const;                        // makes the folder
};

// Every corner of the track's placed objects that can be moved: one per spot of the still
// parts (no part placement, not animated) of each placement.
struct EditCorner {
    int placement = 0;
    std::array<int, 3> spot{};
    std::vector<std::pair<uint16_t, uint16_t>> vertices;  // (part, vertex) at the spot
    std::array<float, 3> file{};                          // world position as the file puts it
    bool open = false;  // on an edge that no other face of its part shares (where pieces meet)
    bool road = false;  // a corner of the road's driven surface or of a painted line (see RoadEdits)
};

// Moves from the welding and the edits: t.welds becomes `base` (the automatic welds) with every
// edited corner's vertices moved by its edit instead. Edits for placements or corners the track
// does not have are left out. pure: the edits are the pure ones, base the welds with the others
// in them; Track::depth_objects is made anew from them (else it is emptied).
void apply_track_edits(Track& t, const std::vector<std::vector<VertexShift>>& base, const TrackEdits& edits, bool pure = false);

// The pure edits built in for a track file ("MAP2H"), or empty.
std::string builtin_pure_edits(const std::string& track);

// (ours) Writes the built-in LIGHTS.TXT, SSAO.TXT, SUNS.TXT and TRACKS\MAPnH_PURE.TXT into dir
// (the folder of CHOICE.DAT) where they are missing. A file that is there is never touched.
// Returns how many were written.
int write_missing_configs(const std::string& dir);

// The edits that change how the road looks: its driven surface (the faces TrackMesh marks kRoad)
// or its painted lines (Face::strip). For a track as load_track made it (no edits applied).
// ops: one per edits.ops (copies, turns and tiling: of a placement with such faces).
struct RoadEdits {
    std::vector<bool> ops;
    std::set<CornerKey> corners;
    std::set<CornerKey> edges;  // (of those) also corners of other faces: the road's edges
};
RoadEdits find_road_edits(const Track& t, const TrackEdits& edits);
// The edits without those (and without the edits of the copies taken out; the copies left
// numbered anew).
TrackEdits without_road_edits(const Track& t, const TrackEdits& edits, const RoadEdits& road);

// The model drawn for a placement now (its own, or the one the pure edits made).
const Model& drawn_model(const Track& t, size_t placement);

// A face to work on: a placement's part and face (as numbered by the edits).
struct FaceRef {
    int placement = -1, part = 0, face = 0;
    bool operator==(const FaceRef&) const = default;
};


// The edit mode's state and operations; nothing in it knows about windows or input.
class TrackEditor {
public:
    // the marks' colours: palette indices
    struct Colors {
        uint8_t corner = 15, hover = 14, selected = 10, gap = 12, shadow = 0;
        std::array<uint8_t, 6> fan{11, 13, 6, 9, 12, 2};  // the corners fanned out (each its own)
        // each colour made lighter, a step more in each table (the face under the mouse pulsing)
        std::vector<std::array<uint8_t, 256>> lighter;
    };
    // A corner's mark on the screen: where the corner is, or (fanned) moved out of a crowd of
    // marks on one spot, round their middle.
    struct Mark {
        int corner = -1;
        float x = 0, y = 0;    // where it is drawn and picked
        float cx = 0, cy = 0;  // where the corner is
        float iz = 0;
        bool seen = false;     // not behind something drawn
        int fanned = -1;       // its place in its crowd (-1: not fanned out)
    };
    // base: the automatic welds (Track::welds as load_track left them); edits: what the
    // track's edit file held. Applies them to the track.
    TrackEditor(Track& track, std::vector<std::vector<VertexShift>> base, TrackEdits edits, bool pure = false);
    bool pure() const { return pure_; }

    const TrackEdits& edits() const { return edits_; }
    const std::vector<EditCorner>& corners() const { return corners_; }
    const std::vector<std::pair<int, int>>& edges() const { return edges_; }
    // Where the corner is drawn now (file position + its edit, or its weld).
    std::array<float, 3> position(int corner) const;

    // The corner (or edge) nearest to screen point mx, my within radius pixels, -1 if none.
    // Corners hidden behind something drawn (by depth's last frame, which drew fb; may be null) are only
    // taken when no visible one is near.
    // Marks on one spot of the screen (in sight, near the mouse at mx, my or the middle of the
    // screen) are fanned out round it: see marks().
    int pick_corner(const Camera& cam, const Framebuffer& fb, const Renderer* depth, float mx, float my, float radius) const;
    std::vector<Mark> marks(const Camera& cam, const Framebuffer& fb, const Renderer* depth, float mx, float my) const;
    // The faces (part, face of the drawn model) the corner is a corner of.
    std::vector<std::pair<int, int>> faces_of(int corner) const;

    // Road lock: the road's driven surface and painted lines (as find_road_edits counts them),
    // their corners and the road pieces cannot be picked; what of them is picked is let go.
    bool road_locked() const { return road_locked_; }
    void set_road_locked(bool on);
    bool road_piece(int placement) const { return size_t(placement) < road_piece_.size() && road_piece_[size_t(placement)]; }
    bool road_face(const FaceRef& drawn) const;
    bool face_is_road(const FaceRef& f) const;  // a face as the edits number it (any drawn face cut from it)
    int pick_edge(const Camera& cam, const Framebuffer& fb, const Renderer* depth, float mx, float my, float radius) const;

    // The selection: items of one corner or two (an edge), in the order they were picked.
    const std::vector<std::vector<int>>& selection() const { return selection_; }
    void clear_selection() {
        selection_.clear();
        faces_.clear();
    }
    // The drawn face under mx, my nearest to the eye (placement -1: none).
    // (drawn: as the drawn model numbers it, not the edits)
    FaceRef pick_face(const Camera& cam, const Framebuffer& fb, float mx, float my, bool drawn = false) const;
    // Picks a face: its corners are one item, and the mesh operations work on it.
    void select_face(const FaceRef& f, bool add);
    const std::vector<FaceRef>& selected_faces() const { return faces_; }
    bool select_piece();  // every corner and face of the pieces that have something picked
    // (pure edits) The pieces that have something picked once more, so far away (world axes), with
    // their edits; the copies are picked then.
    bool copy_pieces(float dx, float dy, float dz);
    // (pure edits) The same, put next to them along an axis (as axis() gives it; sign: which way), as
    // far as they reach along it: the copy's edge on theirs. False also when they have no length that way.
    bool copy_along(const std::array<float, 3>& axis, int sign);
    // (pure edits) The picked pieces' textures tiled, or stretched again; tiled: what they are now.
    bool toggle_tiling(bool& tiled);
    // Every picked face cut up (its parts are picked then); a corner added to the face at mx, my
    // (picked then); the picked faces not drawn. Pure edits only: false otherwise.
    bool split_faces();
    // (pure edits) A flat over the picked corners (three or more spots), with the texture of a face
    // of the first: picked then. why: what was wrong.
    bool make_flat(std::string* why);
    // The flats picked (their operations: the copies' the ones they copy), and what to do to them:
    // the next texture (step: so many on, textures only), the texture of a face, so many more
    // repeats across and along (at least one), a quarter turn more.
    std::vector<const MeshOp*> picked_flats() const;
    bool flat_texture(int step);
    bool flat_texture_of(const FaceRef& f);
    bool flat_tiles(int across, int along);
    bool flat_turn();
    // (pure edits) The texture slid at the picked faces' corners (none picked: at the picked
    // corners, on every face there) by du, dv (256: once across the texture).
    bool slide_texture(int du, int dv);
    // (pure edits) The picked faces made one flat wall: their corners moved straight onto the plane
    // through their middle, and each material's texture laid evenly over them (fitted to how it lies
    // now, each corner kept on its repeat). why: what was wrong.
    // one: the faces (one texture, filling one convex shape) put away for a single flat over
    // them instead, the texture laid on it the same way: no seams between them.
    bool even_wall(std::string* why, bool one = false);
    // The picked face's texture: a back for every face of it on the track (MeshOp::Backs), or
    // the backs taken away again. False (why) when no face is picked.
    bool toggle_backs(std::string* why, bool* now_on = nullptr);
    bool add_point(const FaceRef& f, const Camera& cam, const Framebuffer& fb, float mx, float my);
    bool hide_faces();
    // Dragging what is picked: drag() moves it so far from where it was when the drag began, as one step to undo.
    void begin_drag();
    void drag(float dx, float dy, float dz);
    void end_drag();
    bool dragging() const { return dragging_; }
    bool selected_middle(std::array<float, 3>& middle) const;
    // Adds the item, or takes it out when it is already selected (toggle), else replaces the selection.
    void select(std::vector<int> item, bool add);

    // Snapping: two corners, or two edges (each end with the nearer end of the other), meet
    // half way (meet) or the second goes onto the first (join). With more or other items, all
    // the corners go to their middle, or onto the first one picked. False if nothing moved.
    bool meet() { return snap(false); }
    bool join() { return snap(true); }
    // The ball: the world point under mx, my (what depth's last frame shows there, else as far off as before: reach;
    // a corner near it instead, where there is one), the corners nearer than radius to a point, and
    // all of those put together in the middle of their spots (each spot once, however many corners are
    // there); they are picked then. False if there are not two spots to bring together.
    std::array<float, 3> ball_at(const Camera& cam, const Framebuffer& fb, const Renderer* depth, float mx, float my, int hover_corner, float& reach) const;
    std::vector<int> corners_in(const std::array<float, 3>& middle, float radius) const;
    bool meet_in(const std::array<float, 3>& middle, float radius);
    void draw_ball(const Camera& cam, Framebuffer& fb, const std::array<float, 3>& middle, float radius, const Colors& colors) const;
    bool nudge(float dx, float dy, float dz);  // every selected corner, world axes
    // The picked corners between the first and the last picked onto the straight line through
    // those two (each to its nearest point of it). False with fewer than three, or nothing moved.
    bool line_up();
    // What is picked turned about its middle: axis (world, any length but nought) and degrees.
    bool rotate(const std::array<float, 3>& axis, float degrees);
    // And made larger or smaller about its middle: along an axis (unit length), or (null) every way.
    bool scale(const std::array<float, 3>* axis, float factor);
    // Axis 0..2 (x, y: up, z): the world's, or (own) those of the first picked piece as it stands now.
    std::array<float, 3> axis(int which, bool own) const;
    // A line along the axis through the middle of what is picked.
    // (bold: thicker, for the axis moves are locked to)
    void draw_axis(const Camera& cam, Framebuffer& fb, const std::array<float, 3>& axis, uint8_t color, uint8_t shadow, bool bold = false) const;
    // How far along the axis (unit length) something at `from` goes to keep up with the mouse, the mouse
    // having gone right, up across the view (world units at its distance; along the view matrix's rows).
    static float drag_along(const Camera& cam, const std::array<float, 3>& from, const std::array<float, 3>& axis, float right, float up);
    // Which way (1, -1) along the axis a nudge key goes that points along `key`; keys square to the
    // axis go the way the key does that points along it best. ahead, right: on the ground, as the camera looks.
    static float nudge_way(const std::array<float, 3>& axis, const std::array<float, 3>& key, const std::array<float, 3>& ahead,
                           const std::array<float, 3>& right);
    bool reset_selected();                     // back to the file's (or the weld's) position
    bool undo();
    bool redo();

    // Joints the automatic welding left open: pairs of corners of neighbouring road pieces,
    // each the other's nearest, further apart than `min_gap` units (now, with the edits);
    // widest first. Worked out again after each change.
    const std::vector<std::pair<int, int>>& gaps() const { return gaps_; }
    // Selects the next (dir 1) or previous (-1) gap and returns its middle; false if there is none.
    bool select_gap(int dir, std::array<float, 3>& middle);
    float min_gap = 4.0f;

    // Marks drawn over the picture: corners near the camera, the hovered and selected ones,
    // selected edges and the open gaps.
    // The corners' marks fanned out as marks() says (mx, my: the mouse), and the faces of the
    // hovered corner (and of picked single corners) shaded. lit_face (the face under the mouse) is
    // drawn lighter where it is in sight, by lit (0..1: Colors::lighter's tables).
    void draw_overlay(const Camera& cam, Framebuffer& fb, const Renderer* depth, int hover_corner, int hover_edge,
                      const Colors& colors, float range = 3000.0f, float mx = -1e9f, float my = -1e9f,
                      const FaceRef& lit_face = {}, float lit = 0.0f) const;

    // What is picked as text, to look at or work on outside the game: every corner of the pieces
    // something is picked of, and of those with a corner within `near` units of a picked corner
    // (where it is now, where the file puts it, its spot, picked or not, open or not), and their
    // faces (as drawn: part, face, material, corners). See dump_selection's header line.
    std::string dump_selection(float near = 24.0f) const;

    bool dirty() const { return dirty_; }  // changed since mark_saved()
    void mark_saved() { dirty_ = false; }

private:
    bool snap(bool onto_first);
    void set_position(int corner, const std::array<float, 3>& world);
    struct State {
        std::map<CornerKey, std::array<float, 3>> corners;
        std::vector<MeshOp> ops;
        bool operator==(const State&) const = default;
    };
    State state() const { return {edits_.corners, edits_.ops}; }
    void remember(State before);  // for undo
    void restore(const State& s);
    void commit();   // after a change: apply, find the gaps
    std::set<int> picked_pieces() const;
    void select_pieces(const std::set<int>& pieces);
    void rebuild();  // the corners and edges of the models as they are now; the picked ones kept
    void move_born(const FaceRef& f, const Born& born);
    FaceRef source_face(const FaceRef& drawn) const;
    std::vector<std::array<float, 3>> face_on_screen(const ScreenProjection& project, const FaceRef& drawn) const;
    std::vector<std::pair<int, int>> slid_vertices(const MeshOp& op) const;
    bool add_slide(MeshOp op, int du, int dv, std::set<std::array<int, 3>>& covered);
    bool mesh_op(const MeshOp& op, std::vector<FaceRef>* made);
    std::vector<int> flat_ops() const;  // per placement: its Flat operation (-1: none)
    bool change_flats(const std::function<bool(MeshOp&)>& change);
    void find_gaps();

    Track& track_;
    std::vector<std::vector<VertexShift>> base_;  // the automatic welds
    TrackEdits edits_;
    std::vector<EditCorner> corners_;
    std::vector<std::pair<int, int>> edges_;
    std::vector<std::array<float, 3>> auto_pos_;  // per corner: where the welding draws it
    std::vector<Mat3> rot_;                    // per placement (identity for those without corners)
    std::map<CornerKey, int> index_;           // corner by key
    std::vector<std::vector<std::vector<int>>> corner_of_;  // per placement, part, vertex: its corner (-1: on no face)
    std::vector<std::vector<int>> selection_;
    std::vector<State> undo_, redo_;
    std::vector<FaceRef> faces_;  // picked
    bool pure_ = false, dragging_ = false, road_locked_ = false;
    std::vector<char> road_piece_;  // per placement: it has road faces
    std::vector<int> slot_;         // per placement: its MMP slot (a copy's: the one it copies)
    State drag_from_;
    std::vector<std::pair<int, std::array<float, 3>>> drag_pos_;
    std::vector<std::pair<int, int>> gaps_;
    int gap_at_ = -1;
    bool dirty_ = false;
};

// The track's faces as lines, over the picture: those of the edited and early drawn pieces (the
// ground sheets and cliff walls) in colors.hover, others in colors.corner. see_through: hidden
// lines too.
void draw_wireframe(const Track& t, const Camera& cam, Framebuffer& fb, const Renderer* depth, const TrackEditor::Colors& colors,
                    bool see_through, float range = 40000.0f);

// The edit mode's notes, in a small font of ours (letters, digits, a few signs), scale pixels a
// font pixel, with a shadow.
void draw_overlay_text(Framebuffer& fb, int x, int y, const std::string& text, uint8_t color, uint8_t shadow, int scale);

// Palette indices nearest to the overlay's colours (white, yellow, green, red) in a palette.
// (lighter: with Colors::lighter, for the edit mode)
TrackEditor::Colors overlay_colors(const Palette& palette, bool lighter = false);

} // namespace scr
