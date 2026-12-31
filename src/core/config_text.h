#pragma once
// (ours) Comments in the settings files we read and write as text (SUNS.TXT, LIGHTS.TXT, SSAO.TXT,
// CONTROLS.INI, TRACKS\*.TXT): '#' starts one, on a line of its own or after what a line says, and
// saving a file keeps those in it. (tints.txt, never written, has a reader of its own: its colours
// start with '#' too.)

#include <functional>
#include <string>

namespace scr {

// A line without its comment (nor the byte order mark some editors put first in a file).
std::string strip_comment(std::string line);
// A whole text, each line without its comment.
std::string strip_comments(const std::string& text);

// What a line is about (given without its comment): a line that says something else now, but is
// about the same thing, keeps its comment. Empty: nothing but the same line will do.
using LineKey = std::function<std::string(const std::string&)>;
// The first n words of a line, as a LineKey gives them ("" when there are fewer).
std::string first_words(const std::string& line, int n);

enum class LineOrder {
    Fixed,  // the new text's
    Any,    // the old text's where a line was there already, new lines after them
};

// new_text with old_text's comments and empty lines: those over a line stay over it, one after it
// stays after it. Where a line is gone, what was over it goes over the next one and its own comment
// goes too. Lines that say the same as before are left just as they were. Comments in new_text (a
// heading for a new file) are only used if old_text is empty.
std::string keep_comments(const std::string& old_text, const std::string& new_text, const LineKey& key, LineOrder order);

// Writes text to a file by way of a new one beside it, with the comments of the file as it is now.
bool save_config_text(const std::string& path, const std::string& text, const LineKey& key, LineOrder order);

} // namespace scr
