#include "core/profiler.h"

#include "core/framebuffer.h"
#include "core/track_edit.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>

namespace scr::prof {
std::atomic<bool> g_on{false};

namespace {

constexpr size_t kTraceFrames = 300;   // kept for the trace
constexpr size_t kMaxSamples = 100000;  // frames a number's history is kept for
const char* const kNames[kCount] = {"events", "game step", "blending", "3D geometry", "3D fill", "reflections cube", "HUD/overlays",
                                    "texture upload", "present+vsync", "vsync/GPU wait", "other"};

struct Stat;
struct Node {
    const char* name;
    Stat* stat = nullptr;  // (found the first time)
    std::string path;
    Node* parent = nullptr;
    std::vector<std::unique_ptr<Node>> children;
    std::atomic<uint64_t> ns{0};   // since the last frame
    std::atomic<uint32_t> calls{0};
};
struct Event {
    const char* name;
    uint64_t t0, t1;
    int tid;
};
struct Thread {
    int id = 0;  // 0: the main thread
    Node root{""};
    Node* at = &root;
    std::mutex mutex;  // children being added, events taken
    std::vector<Event> events;
};

std::mutex g_threads_mutex;
std::vector<std::unique_ptr<Thread>> g_threads;
bool g_trace = false;

Thread& this_thread() {
    thread_local Thread* t = nullptr;
    if (!t) {
        std::lock_guard<std::mutex> lock(g_threads_mutex);
        g_threads.push_back(std::make_unique<Thread>());
        t = g_threads.back().get();
        t->id = int(g_threads.size()) - 1;
    }
    return *t;
}

// A number followed over the frames.
struct Stat {
    std::string name;     // the last part of the path
    int depth = 0;
    int order = 0;
    bool ms = true;       // else a plain count
    double now = 0;       // this frame's
    double calls_now = 0;
    bool seen = false;    // this frame
    std::vector<float> samples;
    double calls = 0;
    // since the last short report
    double recent = 0;
    uint64_t recent_frames = 0;
    // for the overlay: the half second so far, and the last one's average
    double half = 0;
    uint64_t half_frames = 0;
    double shown = 0;
};
std::map<std::string, Stat> g_stats;  // by path
int g_order = 0;

Stat& stat(const std::string& path, const char* name, int depth, bool ms) {
    Stat& s = g_stats[path];
    if (s.name.empty()) {
        s.name = name;
        s.depth = depth;
        s.ms = ms;
        s.order = g_order++;
    }
    return s;
}

uint64_t g_ns[kCount]{};
uint64_t g_waited = 0;
std::deque<std::vector<Event>> g_trace_frames;
std::vector<Event> g_frame_events;
std::vector<Event> g_gpu_events;
uint64_t g_frames = 0, g_steps = 0, g_recent_frames = 0, g_recent_steps = 0, g_last_frame = 0, g_since = 0, g_recent_worst = 0, g_recent_ns = 0;
double g_total_ns = 0;
std::vector<float> g_graph, g_graph_gpu;  // the overlay's frame times, ms
uint64_t g_half_since = 0;
double g_gpu_ms = 0;

void close_frame(Stat& s) {
    if (s.seen || !s.samples.empty()) {
        if (s.samples.size() < kMaxSamples) s.samples.push_back(float(s.now));
        s.calls += s.calls_now;
        s.recent += s.now;
        ++s.recent_frames;
        s.half += s.now;
        ++s.half_frames;
    }
    s.now = 0;
    s.calls_now = 0;
    s.seen = false;
}

void take(Node& n, const std::string& path, int depth) {
    for (auto& c : n.children) {
        if (!c->stat) {
            c->path = path + "/" + c->name;
            c->stat = &stat(c->path, c->name, depth, true);
        }
        const uint64_t ns = c->ns.exchange(0, std::memory_order_relaxed);
        const uint32_t calls = c->calls.exchange(0, std::memory_order_relaxed);
        Stat& s = *c->stat;
        if (calls) {
            s.now += double(ns) / 1e6;
            s.calls_now += calls;
            s.seen = true;
        }
        if (!c->children.empty()) take(*c, c->path, depth + 1);
    }
}

double quantile(std::vector<float> v, double q) {
    if (v.empty()) return 0;
    const size_t k = std::min(v.size() - 1, size_t(q * double(v.size() - 1) + 0.5));
    std::nth_element(v.begin(), v.begin() + ptrdiff_t(k), v.end());
    return v[k];
}

double mean(const std::vector<float>& v) {
    double s = 0;
    for (const float x : v) s += x;
    return v.empty() ? 0 : s / double(v.size());
}

std::string escaped(const std::string& s) {
    std::string o;
    for (const char c : s) {
        if (c == '"' || c == '\\') o += '\\';
        o += c;
    }
    return o;
}

} // namespace

uint64_t now_ns() {
    return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

void enable(bool trace) {
    this_thread();  // (the main thread is number 0)
    g_trace = g_trace || trace;
    if (!g_on.exchange(true)) g_since = now_ns();
}

void reset() {
    for (auto& kv : g_stats) {
        Stat& s = kv.second;
        s.samples.clear();
        s.calls = 0;
        s.recent = s.half = 0;
        s.recent_frames = s.half_frames = 0;
    }
    g_trace_frames.clear();
    g_frames = g_steps = g_recent_frames = g_recent_steps = g_recent_worst = g_recent_ns = 0;
    g_total_ns = 0;
    g_since = now_ns();
}

void Zone::begin() {
    Thread& t = this_thread();
    Node* n = nullptr;
    for (auto& c : t.at->children)
        if (c->name == name_ || std::strcmp(c->name, name_) == 0) n = c.get();
    if (!n) {
        std::lock_guard<std::mutex> lock(t.mutex);
        t.at->children.push_back(std::make_unique<Node>());
        n = t.at->children.back().get();
        n->name = name_;
        n->parent = t.at;
    }
    t.at = n;
    node_ = n;
    t0_ = now_ns();
}

void Zone::end() {
    const uint64_t t1 = now_ns();
    Thread& t = this_thread();
    Node* n = static_cast<Node*>(node_);
    n->ns.fetch_add(t1 - t0_, std::memory_order_relaxed);
    n->calls.fetch_add(1, std::memory_order_relaxed);
    t.at = n->parent;
    if (g_trace) {
        std::lock_guard<std::mutex> lock(t.mutex);
        t.events.push_back({name_, t0_, t1, t.id});
    }
}

void waited(uint64_t ns) { g_waited += ns; }

void add(Section s, uint64_t ns) {
    if (!on()) return;
    const uint64_t w = std::min(g_waited, ns);
    g_waited = 0;
    ns -= w;
    g_ns[Wait] += w;
    g_ns[s] += ns;
    if (g_trace) {
        const uint64_t t = now_ns();
        g_frame_events.push_back({kNames[s], t - ns, t, -2});
    }
}

void count(const char* name, double n) {
    if (!on()) return;
    static std::vector<std::pair<const char*, Stat*>> known;  // (by the literal's address: few of them)
    Stat* found = nullptr;
    for (const auto& k : known)
        if (k.first == name) found = k.second;
    if (!found) {
        found = &stat(std::string("counts/") + name, name, 1, false);
        known.push_back({name, found});
    }
    Stat& s = *found;
    s.now += n;
    s.seen = true;
}

void gpu_frame(const std::vector<GpuZone>& zones, int64_t clock_offset) {
    double top = 0;
    std::vector<std::string> path{"gpu"};
    for (const GpuZone& z : zones) {
        path.resize(size_t(z.depth) + 1);
        const std::string p = path.back() + "/" + z.name;
        const double ms = double(z.t1 - z.t0) / 1e6;
        Stat& s = stat(p, z.name, z.depth + 1, true);
        s.now += ms;
        s.calls_now += 1;
        s.seen = true;
        path.push_back(p);
        if (z.depth == 0) top += ms;
        if (g_trace) g_gpu_events.push_back({z.name, uint64_t(int64_t(z.t0) + clock_offset), uint64_t(int64_t(z.t1) + clock_offset), -1});
    }
    Stat& s = stat("gpu", "graphics card", 0, true);
    s.now += top;
    s.seen = true;
    g_gpu_ms = top;
}

void frame_done(bool stepped) {
    if (!on()) return;
    const uint64_t now = now_ns();
    if (g_last_frame) {
        const uint64_t ns = now - g_last_frame;
        g_total_ns += double(ns);
        g_recent_ns += ns;
        g_recent_worst = std::max(g_recent_worst, ns);
        ++g_frames;
        ++g_recent_frames;
        if (stepped) {
            ++g_steps;
            ++g_recent_steps;
        }
        static Stat* frame_stat = nullptr;
        static Stat* section_stat[kCount]{};
        if (!frame_stat) {
            frame_stat = &stat("frame", "frame", 0, true);
            for (int i = 0; i < kCount; ++i) section_stat[i] = &stat(std::string("frame/") + kNames[i], kNames[i], 1, true);
        }
        Stat& f = *frame_stat;
        f.now = double(ns) / 1e6;
        f.seen = true;
        uint64_t total = 0;
        g_ns[Other] = 0;
        for (const uint64_t v : g_ns) total += v;
        g_ns[Other] = ns > total ? ns - total : 0;  // the rest of the loop
        for (int i = 0; i < kCount; ++i) {
            Stat& s = *section_stat[i];
            s.now = double(g_ns[i]) / 1e6;
            s.seen = true;
        }
        {
            std::lock_guard<std::mutex> all(g_threads_mutex);
            for (auto& t : g_threads) {
                std::lock_guard<std::mutex> lock(t->mutex);
                take(t->root, t->id == 0 ? "main" : "workers", 1);
                if (g_trace) {
                    g_frame_events.insert(g_frame_events.end(), t->events.begin(), t->events.end());
                    t->events.clear();
                }
            }
        }
        g_graph.push_back(float(double(ns) / 1e6));
        g_graph_gpu.push_back(float(g_gpu_ms));
        if (g_graph.size() > 512) {
            g_graph.erase(g_graph.begin(), g_graph.begin() + 256);
            g_graph_gpu.erase(g_graph_gpu.begin(), g_graph_gpu.begin() + 256);
        }
        for (auto& kv : g_stats) close_frame(kv.second);
        if (g_trace) {
            g_frame_events.reserve(2000);
        g_frame_events.push_back({"frame", g_last_frame, now, -3});
            g_frame_events.insert(g_frame_events.end(), g_gpu_events.begin(), g_gpu_events.end());
            g_gpu_events.clear();
            g_trace_frames.push_back(std::move(g_frame_events));
            if (g_trace_frames.size() > kTraceFrames) g_trace_frames.pop_front();
        }
        if (now - g_half_since > 500000000ull) {
            g_half_since = now;
            for (auto& kv : g_stats) {
                Stat& s = kv.second;
                s.shown = s.half_frames ? s.half / double(s.half_frames) : 0;
                s.half = 0;
                s.half_frames = 0;
            }
        }
    }
    g_frame_events.clear();
    for (uint64_t& v : g_ns) v = 0;
    g_last_frame = now_ns();  // (the profiler's own work is no part of a frame)
}

std::string report() {
    if (g_recent_frames == 0) return {};
    char buf[256];
    std::string out;
    const double secs = double(g_recent_ns) / 1e9;
    std::snprintf(buf, sizeof buf, "perf: %.1f frames/s (%.1f game steps/s), frame %.2f ms average, %.2f ms worst\n", double(g_recent_frames) / secs,
                  double(g_recent_steps) / secs, double(g_recent_ns) / 1e6 / double(g_recent_frames), double(g_recent_worst) / 1e6);
    out += buf;
    for (int i = 0; i < kCount; ++i) {
        const auto it = g_stats.find(std::string("frame/") + kNames[i]);
        if (it == g_stats.end()) continue;
        const double ms = it->second.recent / double(g_recent_frames);
        std::snprintf(buf, sizeof buf, "  %-16s %7.3f ms/frame %5.1f%%\n", kNames[i], ms, 100.0 * ms * double(g_recent_frames) / (double(g_recent_ns) / 1e6));
        out += buf;
    }
    if (const auto it = g_stats.find("gpu"); it != g_stats.end() && it->second.recent_frames) {
        std::snprintf(buf, sizeof buf, "  %-16s %7.3f ms/frame\n", "graphics card", it->second.recent / double(it->second.recent_frames));
        out += buf;
    }
    for (auto& kv : g_stats) {
        kv.second.recent = 0;
        kv.second.recent_frames = 0;
    }
    g_recent_frames = g_recent_steps = g_recent_worst = g_recent_ns = 0;
    return out;
}

std::string full_report() {
    const auto f = g_stats.find("frame");
    if (f == g_stats.end() || f->second.samples.empty()) return {};
    char buf[256];
    std::string out;
    const std::vector<float>& fs = f->second.samples;
    std::vector<float> worst = fs;
    std::sort(worst.begin(), worst.end(), std::greater<>());
    worst.resize(std::max<size_t>(1, worst.size() / 100));
    std::snprintf(buf, sizeof buf, "%zu frames, %.1f frames/s; frame %.3f ms (median %.3f, 99%% %.3f, worst %.3f); slowest 1%%: %.1f frames/s\n", fs.size(),
                  1000.0 / mean(fs), mean(fs), quantile(fs, 0.5), quantile(fs, 0.99), quantile(fs, 1.0), 1000.0 / mean(worst));
    out += buf;
    std::snprintf(buf, sizeof buf, "%-42s %9s %9s %9s %9s %9s\n", "", "mean", "median", "99%", "worst", "a frame");
    out += buf;
    struct Root {
        const char* path;
        const char* title;
    };
    for (const Root& r : {Root{"frame", "main loop, ms"}, Root{"main", "main thread, ms"}, Root{"workers", "worker threads (added up), ms"},
                          Root{"gpu", "graphics card, ms"}, Root{"counts", "counts"}}) {
        std::vector<std::pair<std::string, const Stat*>> rows;
        for (const auto& kv : g_stats)
            if ((kv.first == r.path || kv.first.rfind(std::string(r.path) + "/", 0) == 0) && !kv.second.samples.empty()) rows.push_back({kv.first, &kv.second});
        if (rows.empty()) continue;
        out += std::string(r.title) + "\n";
        // (a tree: by path, siblings the most costly first)
        std::map<std::string, double> cost;
        for (const auto& [p, s] : rows) cost[p] = mean(s->samples);
        const auto before = [&](const std::string& a, const std::string& b) {
            size_t i = 0;
            for (;;) {
                const size_t ea = a.find('/', i), eb = b.find('/', i);
                const std::string pa = a.substr(0, ea), pb = b.substr(0, eb);
                if (pa != pb) {
                    const double ca = cost.count(pa) ? cost[pa] : 0, cb = cost.count(pb) ? cost[pb] : 0;
                    return ca != cb ? ca > cb : pa < pb;
                }
                if (ea == std::string::npos || eb == std::string::npos) return ea == std::string::npos && eb != std::string::npos;
                i = ea + 1;
            }
        };
        std::sort(rows.begin(), rows.end(), [&](const auto& a, const auto& b) { return before(a.first, b.first); });
        for (const auto& [p, s] : rows) {
            const std::string name = std::string(size_t(s->depth) * 2 + 2, ' ') + s->name;
            const char* fmt = s->ms ? "%-42s %9.3f %9.3f %9.3f %9.3f %9.1f\n" : "%-42s %9.0f %9.0f %9.0f %9.0f\n";
            std::snprintf(buf, sizeof buf, fmt, name.c_str(), mean(s->samples), quantile(s->samples, 0.5), quantile(s->samples, 0.99), quantile(s->samples, 1.0),
                          s->calls / double(s->samples.size()));
            out += buf;
        }
    }
    return out;
}

bool save(const std::string& prefix) {
    bool ok = true;
    std::error_code ec;
    if (const std::filesystem::path p(prefix); p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
    {
        std::ofstream o(prefix + ".txt", std::ios::binary);
        o << full_report();
        ok = ok && bool(o);
    }
    {
        std::ofstream o(prefix + ".csv", std::ios::binary);
        std::vector<std::pair<std::string, const Stat*>> rows;
        for (const auto& kv : g_stats)
            if (!kv.second.samples.empty()) rows.push_back({kv.first, &kv.second});
        std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.second->order < b.second->order; });
        size_t n = 0;
        for (const auto& r : rows) n = std::max(n, r.second->samples.size());
        for (size_t i = 0; i < rows.size(); ++i) o << (i ? "," : "") << '"' << rows[i].first << '"';
        o << '\n';
        for (size_t k = 0; k < n; ++k) {
            for (size_t i = 0; i < rows.size(); ++i) {
                // (the ones that began later: lined up at the end)
                const auto& v = rows[i].second->samples;
                if (i) o << ',';
                if (k + v.size() >= n) o << v[k + v.size() - n];
            }
            o << '\n';
        }
        ok = ok && bool(o);
    }
    if (g_trace) {
        std::ofstream o(prefix + ".json", std::ios::binary);
        o << "{\"displayTimeUnit\":\"ms\",\"traceEvents\":[\n";
        const auto meta = [&](int tid, const std::string& name, int sort) {
            o << "{\"ph\":\"M\",\"pid\":1,\"tid\":" << tid << ",\"name\":\"thread_name\",\"args\":{\"name\":\"" << name << "\"}},\n";
            o << "{\"ph\":\"M\",\"pid\":1,\"tid\":" << tid << ",\"name\":\"thread_sort_index\",\"args\":{\"sort_index\":" << sort << "}},\n";
        };
        meta(1000, "frames", 0);
        meta(1001, "main loop", 1);
        meta(1002, "graphics card", 3);
        for (size_t i = 0; i < g_threads.size(); ++i) meta(int(i), i == 0 ? "main thread" : "worker " + std::to_string(i), i == 0 ? 2 : int(i) + 4);
        bool first = true;
        char buf[256];
        for (const auto& fr : g_trace_frames)
            for (const Event& e : fr) {
                const int tid = e.tid == -3 ? 1000 : e.tid == -2 ? 1001 : e.tid == -1 ? 1002 : e.tid;
                std::snprintf(buf, sizeof buf, "%s{\"ph\":\"X\",\"pid\":1,\"tid\":%d,\"name\":\"%s\",\"ts\":%.3f,\"dur\":%.3f}", first ? "" : ",\n", tid,
                              escaped(e.name).c_str(), double(e.t0) / 1000.0, double(e.t1 - e.t0) / 1000.0);
                o << buf;
                first = false;
            }
        o << "\n]}\n";
        ok = ok && bool(o);
    }
    return ok;
}

void draw_overlay(Framebuffer& fb, const std::string& device, int window_w, int window_h) {
    const auto colors = overlay_colors(fb.palette());
    const int w = fb.width(), h = fb.height(), unit = std::max(1, h / 540);
    const auto put = [&](int x, int y, uint8_t c) {
        if (x < 0 || y < 0 || x >= w || y >= h) return;
        fb.at(x, y) = c;
        fb.touch(x, y, x + 1, y + 1);
        fb.erase_plane(x, y, x + 1, y + 1);
        if (uint8_t* cover = fb.cover()) cover[size_t(y) * size_t(w) + size_t(x)] = Framebuffer::kCovered;
    };
    // the graph: the last frames, 1 ms = 4 units high, lines at 60 and 144 frames a second
    const int gw = std::min(w - 8, 256 * unit), gh = 100 * unit, gx = w - gw - 4 * unit, gy = h - gh - 4 * unit;
    for (int y = 0; y < gh; ++y)
        for (int x = 0; x < gw; ++x) put(gx + x, gy + y, colors.shadow);
    const auto level = [&](double ms) { return gy + gh - 1 - int(std::min(ms * 4.0, 99.0) * unit); };
    for (const double ms : {1000.0 / 60, 1000.0 / 144})
        for (int x = 0; x < gw; x += 4 * unit)
            for (int k = 0; k < unit; ++k) put(gx + x + k, level(ms), colors.corner);
    const int n = int(g_graph.size());
    for (int x = 0; x < gw / unit; ++x) {
        const int i = n - gw / unit + x;
        if (i < 0) continue;
        for (int y = level(g_graph[size_t(i)]); y < gy + gh; ++y)
            for (int k = 0; k < unit; ++k) put(gx + x * unit + k, y, g_graph[size_t(i)] > 1000.0f / 60 ? colors.gap : colors.selected);
        for (int k = 0; k < unit; ++k) put(gx + x * unit + k, level(g_graph_gpu[size_t(i)]), colors.hover);
    }
    // the averages: the main loop, the graphics card, the costliest zones
    char buf[96];
    const int ts = std::max(1, h / 540), tx = w - 210 * ts;
    int y = gy - 10 * ts;
    std::vector<std::pair<std::string, const Stat*>> rows;
    for (const auto& kv : g_stats)
        if (kv.second.ms && kv.second.depth <= 2 && kv.second.shown >= 0.02) rows.push_back({kv.first, &kv.second});
    std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    for (const auto& [p, s] : rows) {
        std::snprintf(buf, sizeof buf, "%-*s%s %.2f", s->depth * 2, "", p.rfind("gpu/", 0) == 0 ? ("GPU " + s->name).c_str() : s->name.c_str(), s->shown);
        draw_overlay_text(fb, tx, y, buf, p == "frame" || p == "gpu" ? colors.hover : colors.corner, colors.shadow, ts);
        y -= 9 * ts;
    }
    const auto f = g_stats.find("frame");
    if (f != g_stats.end() && f->second.shown > 0) {
        std::snprintf(buf, sizeof buf, "%.0f FPS", 1000.0 / f->second.shown);
        draw_overlay_text(fb, tx, y, buf, colors.selected, colors.shadow, ts);
        y -= 9 * ts;
    }
    // (in the same column; a long name begins further left)
    const auto line = [&](const std::string& s) {
        const int x = std::max(0, std::min(tx, w - 4 * ts - int(s.size()) * 6 * ts));
        draw_overlay_text(fb, x, y, s, colors.corner, colors.shadow, ts);
        y -= 9 * ts;
    };
    std::string size = std::to_string(w) + "x" + std::to_string(h);
    if (window_w != w || window_h != h) size += " IN " + std::to_string(window_w) + "x" + std::to_string(window_h);
    line(size);
    line(device);
}

} // namespace scr::prof
