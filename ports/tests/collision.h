// Collision adapter fixture. Both widths have the same flags and different
// aligned pointers, including the owner array and callback that must survive
// a query made on behalf of a mod.
#pragma once
#include <windows.h>
#include "world.h"

namespace collision_test {
float corners[3][3]{{-20, 0, -20}, {0, 0, 20}, {20, 0, -20}};
struct Face {
    unsigned flags;
    float *points[3];
    float plane[4];
} ground{0x01000005, {corners[0], corners[1], corners[2]}, {0, -1, 0, 0}};
struct Sphere {
    unsigned flags;
    void *frame;
    float x, y, z, radius;
} sphere{0x01000082, nullptr, -23, -4, -22, .75f};
struct Pole {
    unsigned flags;
    void *frame;
    float x, z, radius;
} pole{0x01000084, nullptr, -26, -24, .5f};
struct Ball {
    unsigned flags;
    void *frame;
    unsigned classes;
    void *cell;
    float sphere[4], rest[7];
    void *matrix, *inverse, *owner;
} body{0x42, nullptr, 0x201, nullptr, {4, 2, 10, 1}, {}, nullptr, nullptr, &scene::car};
void *faces[]{&ground, &ground, &sphere, &pole};
Ball *bodies[]{&body, nullptr, &body};
struct StaticCell { unsigned count; void **begin; } sc{4, faces}, *statics[]{&sc};
struct DynamicCell {
    unsigned header[sizeof(void *) == 8 ? 2 : 3];
    Ball **begin, **end;
} dc{{}, bodies, bodies + 3}, *dynamics[]{&dc};
struct Level {
    float box[6]; unsigned nx, nz;
    void *extra[3];
    StaticCell **cells;
} level{{-30, -30, 30, 30, 60, 60}, 1, 1, {}, statics};
struct Dyn {
    float box[4]; unsigned nx, nz;
    DynamicCell **cells;
} dyn{{-30, -30, 60, 60}, 1, 1, dynamics};
char names[2][0x170]{"Default", "Street"};
void *materials = names;
unsigned count = 2;
struct State {
    unsigned pad;
    Level *level;
    Dyn *moving;
    void *callback, *owners;
    unsigned count;
} state{0, &level, &dyn, &ground, faces, 2};

void *query(void *p, const float *from, float radius, float *at, float *normal, unsigned m, unsigned s) {
    auto &st = *static_cast<State *>(p);
    const bool skip = !st.callback && st.count == 1 && st.owners && *static_cast<void **>(st.owners) == &body;
    if (!skip && (st.callback != &ground || st.owners != faces || st.count != 2)) return nullptr;
    if (skip && from[0] == 99.f) RaiseException(0xe001c01d, 0, 0, nullptr);
    bool dynamic = !skip && !(m & 0x200);
    if (!dynamic && s) return nullptr;
    at[0] = from[0]; at[1] = radius + (dynamic ? 3 : 0); at[2] = from[2]; normal[1] = 1;
    return dynamic ? static_cast<void *>(&body) : static_cast<void *>(&ground);
}
MmlEngineCollision binding{
    sizeof(MmlEngineCollision), &state, offsetof(State, level), offsetof(State, moving), offsetof(State, callback),
    offsetof(State, owners), offsetof(State, count),
    [](void *p, const float *f, const float *, float *a, float *n, unsigned m, unsigned s) {
        return query(p, f, 0, a, n, m, s);
    },
    [](void *p, const float *f, const float *, float r, float *a, float *n, unsigned m, unsigned s) {
        return query(p, f, r, a, n, m, s);
    },
    [](void *p, void *owners, unsigned n, void *cb) {
        auto &st = *static_cast<State *>(p);
        st.owners = owners; st.count = n; st.callback = cb;
    }, &materials, &count
};
} // namespace collision_test
