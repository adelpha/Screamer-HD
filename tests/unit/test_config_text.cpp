#include "testing.h"

#include "core/config_text.h"
#include "core/flood_lights.h"
#include "core/track_edit.h"

#include <filesystem>
#include <fstream>
#include <sstream>

using namespace scr;

namespace {
const LineKey kTrack = [](const std::string& l) { return first_words(l, 1); };
std::string read(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}
} // namespace

TEST_CASE("settings files' comments: taken off a line") {
    CHECK(strip_comment("MAP1 1 2 # moon") == "MAP1 1 2 ");
    CHECK(strip_comment("\xef\xbb\xbf# all of it").empty());
    CHECK(strip_comments("# a\non 400 # b\r\n0.8") == "\non 400 \n0.8\n");
}

TEST_CASE("settings files' comments: kept when a file is saved") {
    const std::string old =
        "# my suns\n\nMAP4 1 1   # the moon\n# the first track\nMAP1  5 5 # as it was\n#MAP2 9 9\n# the last\nMAP3 3 3 # gone\n# the end\n";
    // in the file's order, new lines last; what says the same is left as it was
    CHECK(keep_comments(old, "# heading\nMAP1 5 5\nMAP4 2 2\nMAP6 6 6\n", kTrack, LineOrder::Any) ==
          "# my suns\n\nMAP4 2 2  # the moon\n# the first track\nMAP1  5 5 # as it was\nMAP6 6 6\n#MAP2 9 9\n# the last\n# the end\n");
    // or in the new text's
    CHECK(keep_comments("# a\nx 1\n# b\ny 1 # c\n", "z 1\ny 2\nx 1\n", kTrack, LineOrder::Fixed) == "z 1\n# b\ny 2  # c\n# a\nx 1\n");
    // of lines about the same thing, the one that says the same first
    CHECK(keep_comments("x 1 # one\nx 2 # two\n", "x 2\n", kTrack, LineOrder::Any) == "x 2 # two\n");
    // a heading only for a new file
    CHECK(keep_comments("\n", "# heading\nx 1\n", kTrack, LineOrder::Any) == "# heading\nx 1\n");
    CHECK(keep_comments("x 1\n", "# heading\nx 1\n", kTrack, LineOrder::Any) == "x 1\n");
}

TEST_CASE("settings files' comments: floodlights put in and taken away") {
    const std::string old =
        "# the stands\nMAP4 0 1000 0 0 -1 0 255 255 255 4 50 row 2 to 1000 1000 0 3   # three\n# off: MAP4 1 1 1 0 -1 0 1 1 1 1 50\nMAP1 7 8 9 0 0 1 1 2 3 4 50 # one\nwhat is this\n";
    std::istringstream in(old);
    auto lights = parse_flood_lights(in);
    REQUIRE(lights.size() == 4);
    const auto saved = [&]() { return keep_comments(old, flood_lights_text(old, lights), nullptr, LineOrder::Any); };
    CHECK(saved() == old);
    FloodLight more = lights[3];
    more.pos[0] = 70;
    lights.push_back(more);
    CHECK(saved() == old + format_flood_light(more) + "\n");
    // one of the three: the other two get lines of their own
    lights.erase(lights.begin() + 1);
    const std::string two = saved();
    CHECK(two.find(" to ") == std::string::npos);
    CHECK(two.find("# the stands\n") == 0);
    CHECK(two.find("MAP1 7 8 9 0 0 1 1 2 3 4 50 # one\n") != std::string::npos);
    std::istringstream again(two);
    CHECK(parse_flood_lights(again).size() == 4);
}

TEST_CASE("settings files' comments: track edits, and the file's line ends") {
    const auto dir = std::filesystem::temp_directory_path() / "screamer_config_text";
    std::filesystem::create_directories(dir);
    const std::string path = (dir / "MAP1H.TXT").string();
    std::ofstream(path, std::ios::binary) << "# mine\r\ntrack MAP1H 100\r\n# the bridge\r\nturn 3 0 100 0 # straight\r\n#hide 4 0 0\r\ncorner 5 1 2 3 10 0 0 # up a bit\r\n";
    TrackEdits e;
    REQUIRE(e.load(path));
    REQUIRE(e.ops.size() == 1);
    e.ops[0].at[1] = 200;
    e.corners.begin()->second[0] = 20;
    REQUIRE(e.save(path));
    CHECK(read(path) ==
          "# mine\r\ntrack MAP1H 100\r\n# the bridge\r\nturn 3 0 200 0  # straight\r\n#hide 4 0 0\r\ncorner 5 1 2 3 20 0 0  # up a bit\r\n");
    TrackEdits back;
    REQUIRE(back.load(path));
    CHECK(back.corners == e.corners);
    std::filesystem::remove_all(dir);
}
