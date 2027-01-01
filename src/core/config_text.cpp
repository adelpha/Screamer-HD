#include "core/config_text.h"

#include <algorithm>
#include <climits>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <vector>

namespace scr {

namespace {

const char* const kBom = "\xef\xbb\xbf";

std::vector<std::string> lines_of(const std::string& text) {
    std::vector<std::string> out;
    std::istringstream in(text.rfind(kBom, 0) == 0 ? text.substr(3) : text);
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        out.push_back(line);
    }
    return out;
}

struct OldLine {
    std::string raw;      // as it is in the file
    std::string words;    // what it says
    std::string comment;  // from its '#' on
    std::string over;     // the comments and empty lines over it, each with its newline
    bool used = false;
};

} // namespace

std::string strip_comment(std::string line) {
    if (line.rfind(kBom, 0) == 0) line.erase(0, 3);
    if (const size_t hash = line.find('#'); hash != std::string::npos) line.resize(hash);
    return line;
}

std::string strip_comments(const std::string& text) {
    std::string out;
    for (const std::string& line : lines_of(text)) out += strip_comment(line) + '\n';
    return out;
}

std::string first_words(const std::string& line, int n) {
    std::istringstream in(line);
    std::string out, w;
    for (int i = 0; i < n; ++i) {
        if (!(in >> w)) return {};
        if (i) out += ' ';
        out += w;
    }
    return out;
}

std::string keep_comments(const std::string& old_text, const std::string& new_text, const LineKey& key, LineOrder order) {
    // (its words, a space between them)
    const auto words_of = [](const std::string& line) {
        std::istringstream in(strip_comment(line));
        std::string out;
        for (std::string w; in >> w;) out += (out.empty() ? "" : " ") + w;
        return out;
    };
    std::vector<OldLine> old;
    std::string over;
    bool empty = true;
    for (const std::string& line : lines_of(old_text)) {
        OldLine o;
        o.words = words_of(line);
        empty = empty && o.words.empty() && line.find('#') == std::string::npos;
        if (o.words.empty()) {
            over += line + '\n';
            continue;
        }
        o.raw = line;
        if (const size_t hash = line.find('#'); hash != std::string::npos) o.comment = line.substr(hash);
        o.over = std::move(over);
        over.clear();
        old.push_back(std::move(o));
    }
    if (empty) return new_text;

    struct NewLine {
        std::string text, words;
        int was = -1;  // its line in the old text
    };
    std::vector<NewLine> now;
    for (const std::string& line : lines_of(new_text))
        if (std::string w = words_of(line); !w.empty()) now.push_back({line, std::move(w)});
    // the lines that say the same first, then those about the same thing; of several, in order
    for (const bool same : {true, false}) {
        const auto name = [&](const std::string& words) { return same ? words : key ? key(words) : std::string(); };
        std::map<std::string, std::vector<int>> at;  // (the last first)
        for (int i = int(old.size()) - 1; i >= 0; --i)
            if (!old[size_t(i)].used)
                if (const std::string k = name(old[size_t(i)].words); !k.empty()) at[k].push_back(i);
        for (NewLine& n : now) {
            if (n.was >= 0) continue;
            const auto it = at.find(name(n.words));
            if (it == at.end() || it->second.empty()) continue;
            n.was = it->second.back();
            it->second.pop_back();
            old[size_t(n.was)].used = true;
        }
    }
    // what was over a line that is gone: over the next that is not (over: after them all)
    std::string gone;
    for (OldLine& o : old) {
        gone += o.over;
        o.over.clear();
        if (o.used) o.over.swap(gone);
    }
    over = gone + over;
    if (order == LineOrder::Any)
        std::stable_sort(now.begin(), now.end(), [](const NewLine& a, const NewLine& b) { return (a.was < 0 ? INT_MAX : a.was) < (b.was < 0 ? INT_MAX : b.was); });

    std::string out;
    for (const NewLine& n : now) {
        if (n.was < 0) {
            out += n.text + '\n';
            continue;
        }
        const OldLine& o = old[size_t(n.was)];
        out += o.over;
        if (o.words == n.words) out += o.raw;
        else out += n.text + (o.comment.empty() ? "" : "  " + o.comment);
        out += '\n';
    }
    return out + over;
}

bool save_config_text(const std::string& path, const std::string& text, const LineKey& key, LineOrder order) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path to(path);
    std::string old;
    if (fs::exists(to, ec)) {
        std::ifstream in(to, std::ios::binary);
        if (!in) return false;  // (its comments would be lost)
        old.assign(std::istreambuf_iterator<char>(in), {});
        if (in.bad()) return false;
    }
    std::string out = keep_comments(old, text, key, order);
    if (old.find("\r\n") != std::string::npos) {
        // (lines end as they did)
        std::string crlf;
        for (const char c : out) {
            if (c == '\n') crlf += '\r';
            crlf += c;
        }
        out = std::move(crlf);
    }
    if (to.has_parent_path()) fs::create_directories(to.parent_path(), ec);
    const std::string tmp = path + ".new";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f << out;
        f.close();
        if (!f) return false;
    }
    fs::rename(tmp, to, ec);
    return !ec;
}

} // namespace scr
