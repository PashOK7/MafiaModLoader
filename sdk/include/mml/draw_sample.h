// A CPU draw observation shared by native D3D8 and SDK scene observers.
#pragma once
#include <cstdint>

namespace mml_draw_probe {
struct Point { float x=0,y=0,z=0; };
struct Sample {
    const void *visual=nullptr,*copied_mesh=nullptr;
    uint64_t frame=0,copy_frame=0,ms=0;
    unsigned vertices=0,range_vertices=0,base=0,first=0;
    bool matched=false;
    bool indexed=false; // true when the consumer visited actual indices
    float world[16]{};
    Point center{},lo{},hi{};
};
} // namespace mml_draw_probe
