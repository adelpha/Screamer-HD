#pragma once
// (ours) The geometry a track needs to be drawn by depth alone. The original draws the ground
// sheets and cliff walls of the scenery (Model::draw_class 3) before everything else, so they
// run through the feet of buildings, hills and roads without ever covering them. A depth
// patch says, face by face, how far down the sheets are dented and which bits are cut out so
// that they no longer do. tools/depthcheck works the patches out; only what is drawn changes
// (Track::depth_objects), and only when the renderer draws by depth alone.
//
//   track MAP2H 1423                               the track file, its number of placements
//   face <placement> <part> <face> <columns> <rows>
//   (rows + 1) lines of (columns + 1) numbers      how far each grid corner is moved down
//   (rows) lines of (columns) characters           '.' kept, 'x' cut out
// The grid runs from corner 0 of the face to corner 1 (columns) and to corner 3 (rows).

#include "core/track.h"

#include <cstdint>
#include <map>
#include <string>
#include <tuple>
#include <vector>

namespace scr {

struct FacePatch {
    int columns = 1, rows = 1;
    std::vector<float> drop;   // (columns + 1) * (rows + 1)
    std::vector<uint8_t> cut;  // columns * rows
    FacePatch() = default;
    FacePatch(int c, int r) : columns(c), rows(r), drop(size_t((c + 1) * (r + 1))), cut(size_t(c * r)) {}
    bool empty() const;
};

struct DepthPatch {
    std::string track;
    size_t placements = 0;
    std::map<std::tuple<int, int, int>, FacePatch> faces;  // placement, part, face

    bool parse(const std::string& text, std::string* error = nullptr);
    std::string serialize() const;
};

// The patch built in for a track file ("MAP2H"; src/core/depth), or empty.
std::string builtin_depth_patch(const std::string& track);

// Track::depth_objects and depth_object from the patch. Faces that are not quads are left as they are.
void apply_depth_patch(Track& t, const DepthPatch& patch);

} // namespace scr
