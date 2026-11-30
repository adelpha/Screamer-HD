#include "video/gl_prof.h"

#include "core/profiler.h"

#include <vector>

namespace scr::gl {
namespace {

constexpr size_t kLatency = 6;  // frames until a frame's times are read

struct Open {
    const char* name;
    int depth;
    size_t q0, q1;  // in Frame::queries
};
struct Frame {
    std::vector<GLuint> queries;
    size_t used = 0;
    std::vector<Open> zones;
    int64_t offset = 0;
};
Frame g_frames[kLatency];
size_t g_at = 0;
int g_depth = 0;

size_t stamp(Frame& f) {
    if (f.used == f.queries.size()) {
        GLuint q = 0;
        GenQueries(1, &q);
        f.queries.push_back(q);
    }
    QueryCounter(f.queries[f.used], GL_TIMESTAMP);
    return f.used++;
}

} // namespace

GpuZone::GpuZone(const char* name) {
    if (!prof::on()) return;
    Frame& f = g_frames[g_at];
    at_ = int(f.zones.size());
    f.zones.push_back({name, g_depth++, 0, 0});
    f.zones.back().q0 = stamp(f);
}

GpuZone::~GpuZone() {
    if (at_ < 0) return;
    Frame& f = g_frames[g_at];
    --g_depth;
    if (size_t(at_) < f.zones.size()) f.zones[size_t(at_)].q1 = stamp(f);
}

void gpu_frame_done() {
    if (!prof::on()) return;
    {
        Frame& f = g_frames[g_at];
        GLint64 t = 0;
        GetInteger64v(GL_TIMESTAMP, &t);
        f.offset = int64_t(prof::now_ns()) - int64_t(t);
    }
    g_at = (g_at + 1) % kLatency;
    Frame& f = g_frames[g_at];  // the oldest
    if (f.used) {
        GLint there = 0;
        GetQueryObjectiv(f.queries[f.used - 1], GL_QUERY_RESULT_AVAILABLE, &there);
        if (there) {
            std::vector<prof::GpuZone> out;
            for (const Open& z : f.zones) {
                GLuint64 t0 = 0, t1 = 0;
                GetQueryObjectui64v(f.queries[z.q0], GL_QUERY_RESULT, &t0);
                GetQueryObjectui64v(f.queries[z.q1], GL_QUERY_RESULT, &t1);
                out.push_back({z.name, z.depth, t0, t1 > t0 ? t1 : t0});
            }
            prof::gpu_frame(out, f.offset);
        }
    }
    f.used = 0;
    f.zones.clear();
}

void gpu_prof_free() {
    for (Frame& f : g_frames) {
        if (!f.queries.empty()) DeleteQueries(GLsizei(f.queries.size()), f.queries.data());
        f = Frame{};
    }
    g_depth = 0;
}

} // namespace scr::gl
