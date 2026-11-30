#pragma once
// The profiler's graphics card times (core/profiler.h): a pair of timestamps round each zone,
// read back some frames later, when they are there without waiting for them.

#include "video/gl_api.h"

namespace scr::gl {

class GpuZone {
public:
    explicit GpuZone(const char* name);
    ~GpuZone();
    GpuZone(const GpuZone&) = delete;
    GpuZone& operator=(const GpuZone&) = delete;

private:
    int at_ = -1;
};

// After a frame's last zone (the presenter, before it swaps).
void gpu_frame_done();
// With the context that made them still current.
void gpu_prof_free();

} // namespace scr::gl
