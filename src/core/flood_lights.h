#pragma once
// (ours) Floodlights: spotlights placed by hand over a track (LIGHTS.TXT), with a rig drawn for
// them: a dark bar along each row of them, a glowing disc under it for each lamp, or a picture of
// the textures folder's (TRACK_floodframe.png) for each lamp in place of both. The hardware
// renderer, lit, makes each one a lamp (baked with its shadows) shining where it is aimed.
//
// LIGHTS.TXT, a light a line ('#' starts a comment):
//   TRACK  X Y Z  [aim] AX AY AZ  R G B  STRENGTH  CONE  [row N]  [size S]  [to X2 Y2 Z2 COUNT]
// where it is (world; y up), the way it shines, its colour (0-255), how bright (1: about a street
// lamp of MAP4's), the cone's width in degrees, the row of the rig it hangs from (lights of one
// row share a bar; none: a disc alone), its disc's width (default kFloodDisc; as bright whatever
// the size), and "to": COUNT lights evenly from X Y Z to X2 Y2 Z2.

#include <cstddef>
#include <istream>
#include <string>
#include <vector>

namespace scr {

struct TrackMesh;

struct FloodLight {
    std::string track;           // MAP1..MAP6
    float pos[3]{};              // the disc's middle (world)
    float aim[3]{0, -1, 0};      // the way it shines (unit)
    float rgb[3]{255, 245, 220};
    float strength = 8.0f;
    float cone = 50.0f;          // degrees across
    int row = -1;                // its rig's bar (-1: none)
    float size = 140.0f;         // its disc's width (as bright whatever the size)
    bool operator==(const FloodLight&) const = default;
};

// The lights of a file's text (lines it cannot read are left out; how many, in bad if given).
std::vector<FloodLight> parse_flood_lights(std::istream& in, int* bad = nullptr);
// A light as a line of the file (no newline).
std::string format_flood_light(const FloodLight& l);
// The file's text for these lights, from the text it has (for keep_comments): a line whose lights
// are all still there stays as it is (a "to" line too), as does one it cannot read; then the rest.
std::string flood_lights_text(const std::string& old_text, const std::vector<FloodLight>& lights);
// Those of one track.
std::vector<FloodLight> flood_lights_of(const std::vector<FloodLight>& all, const std::string& track);
// A picture to draw the rig with in place of the bars and discs (TRACK_floodframe.png,
// TexturePack::load_flood_frame): its size and the material numbers its two sides have in the mesh,
// after the track's own.
struct FloodPicture {
    int width = 0, height = 0;  // (0: none)
    int front = -1, back = -1;
    bool operator==(const FloodPicture&) const = default;
};
// The rig's triangles at the end of the mesh (TrackMesh::rig) and the lights (TrackMesh::floods).
// With a picture: one for each light, its middle where the light is, facing where it shines, level
// along its row; kFloodPicture times as wide as its disc would be, but no wider than from one
// light of the row to the next.
void add_flood_rig(const std::vector<FloodLight>& lights, TrackMesh& mesh, const FloodPicture& picture = {});

// The rig's measures: the bar's cross-section (at least; more for larger discs), how far past its
// end lamps; the discs' width (unless given).
constexpr float kFloodBar = 120.0f, kFloodBarPast = 200.0f, kFloodDisc = 140.0f, kFloodPicture = 4.0f;

} // namespace scr
