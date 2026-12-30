#pragma once
// The frame profiler (--perf, --profile, F11). Off, a zone costs one test of a flag.
//
//   prof::Zone z("geometry");      the time to the end of the scope, on any thread; zones inside
//                                  it are listed under it (what the worker threads spend is
//                                  added up under "worker threads")
//   prof::count("triangles", n);   added up over the frame (main thread)
//   prof::add(Section, ns)         the main loop's sections, which make up the whole frame
//   prof::gpu_frame(...)           a frame's GPU zones (video/gl_prof.h), some frames later
//
// report() gives every number's mean, median, 99th percentile and worst, per frame; save()
// also writes them frame by frame (CSV) and the last frames as a trace for ui.perfetto.dev or
// chrome://tracing (JSON).

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

namespace scr {
class Framebuffer;
namespace prof {

enum Section : int {
    Events,       // SDL events
    Step,         // one game step: input, physics, CPU cars, sound, camera
    Tween,        // copying and blending the state drawn between steps
    Geometry,     // 3D scene: transforming, clipping, projecting (renderer begin + draw_*)
    Fill,         // 3D scene: filling the pixels (renderer finish, all threads), or handing it to the graphics card
    Cube,         // the reflections' cube (hardware renderer)
    Hud,          // HUD, overlays, menus
    Upload,       // the framebuffer into the texture (palette conversion)
    Present,      // scaling to the window and presenting
    Wait,         // waiting for the screen or the graphics card (waited())
    Other,        // the rest of the loop
    kCount
};

extern std::atomic<bool> g_on;
inline bool on() { return g_on.load(std::memory_order_relaxed); }
// trace: also keep the zones of the last frames (save()).
void enable(bool trace = false);
// Nothing measured so far counts (a warm-up is over).
void reset();

uint64_t now_ns();
void add(Section s, uint64_t ns);
// Of the section being timed, so much was only waiting for the graphics card or the screen (a call
// that the driver holds up while it has queued enough).
void waited(uint64_t ns);
void count(const char* name, double n);
// A frame is over. drawn: a new picture was made, else only the loop went round.
void frame_done(bool stepped);
// Averages since the last report (and resets them); empty before any frame.
std::string report();
// The same since the start or reset(), in full.
std::string full_report();
// PREFIX.txt, PREFIX.csv and (traced) PREFIX.json.
bool save(const std::string& prefix);

struct GpuZone {
    const char* name;
    int depth;
    uint64_t t0, t1;  // the graphics card's clock, ns
};
// clock_offset: what to add to the graphics card's clock to get now_ns().
void gpu_frame(const std::vector<GpuZone>& zones, int64_t clock_offset);

class Zone {
public:
    explicit Zone(const char* name) : name_(on() ? name : nullptr) {
        if (name_) begin();
    }
    ~Zone() {
        if (name_) end();
    }
    Zone(const Zone&) = delete;
    Zone& operator=(const Zone&) = delete;

private:
    void begin();
    void end();
    const char* name_;
    void* node_ = nullptr;
    uint64_t t0_ = 0;
};

// The frame times as a graph and the averages of the last half second, over the picture; above them
// the graphics card (device) and the picture's size, with the window's where they differ.
void draw_overlay(Framebuffer& fb, const std::string& device, int window_w, int window_h);

} // namespace prof
} // namespace scr
