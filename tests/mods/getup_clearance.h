#pragma once
#include "mml/mml.h"
#include <cmath>
#include <initializer_list>

// A forward sweep alone cannot exclude an initial overlap. The native
// solver can ignore a separating ray, then depenetrate on a different
// tangent of the get-up clip. Require room for the entire next step in
// any direction, using the live car's oriented shapes.
inline bool GetUpClearance(const MmlHost *h, MmlMod *m, void *car, const float at[3], float radius, float step) {
    if (!MML_HAS(h, world_shapes)) return false;
    float lo[3], hi[3];
    for (int i = 0; i != 3; ++i) {
        lo[i] = at[i] - 6.f;
        hi[i] = at[i] + 6.f;
    }
    MmlShape shapes[128];
    const int count = h->world_shapes(m, lo, hi, MML_WORLD_MOVING, shapes, 128);
    if (count < 1 || count >= 128) return false;
    bool found = false;
    for (int i = 0; i < count; ++i) {
        const auto &s = shapes[i];
        if (s.actor != car) continue;
        found = true;
        const float x = at[0] - s.center[0], y = at[1] - s.center[1], z = at[2] - s.center[2];
        float separation = 0;
        if (s.kind == MML_SHAPE_BOX) {
            float d2 = 0;
            for (int k = 0; k < 3; ++k) {
                const auto *axis = s.axes + k * 3;
                const float d = std::fabs(x * axis[0] + y * axis[1] + z * axis[2]) - s.half[k];
                if (d > 0) d2 += d * d;
            }
            separation = std::sqrt(d2);
        } else if (s.kind == MML_SHAPE_SPHERE)
            separation = std::sqrt(x*x + y*y + z*z) - s.half[0];
        else return false;
        if (!(separation > radius + step)) return false;
    }
    return found;
}

// Place a real corner beside the old path. A glancing entry near the
// beginning can obstruct the old sweep while the whole next step is clear.
inline bool PlaceGetUpCar(const MmlHost *h, MmlMod *m, void *car, const float from[3],
                         const float to[3], const float step[3], float hit[3]) {
    const float dx = to[0] - from[0], dz = to[2] - from[2], len = std::hypot(dx, dz);
    if (!MML_HAS(h, world_shapes) || len < .3f) return false;
    const MmlVec3 along{dx / len, 0, dz / len};
    const MmlVec3 side{-along.z, 0, along.x};
    const MmlVec3 dir{(side.x + along.x) * .70710678f, 0, (side.z + along.z) * .70710678f};
    const MmlVec3 p{from[0], from[1] - .45f, from[2]};
    if (!h->actor_teleport(m, car, &p, &dir)) return false;
    float low[3], high[3];
    for (int i = 0; i != 3; ++i) {
        low[i] = from[i] - 6.f;
        high[i] = from[i] + 6.f;
    }
    const float end[]{to[0] + step[0], to[1] + step[1], to[2] + step[2]};
    MmlShape boxes[128];
    const int count = h->world_shapes(m, low, high, MML_WORLD_MOVING, boxes, 128);
    if (count < 1 || count >= 128) return false;
    for (float sign : {1.f, -1.f}) {
        for (int i = 0; i < count; ++i) {
            const auto &s = boxes[i];
            if (s.actor != car || s.kind != MML_SHAPE_BOX) continue;
            float x = s.center[0] - p.x, z = s.center[2] - p.z;
            for (int k = 0; k < 3; ++k) {
                const auto *axis = s.axes + k * 3;
                const float dot = sign * (side.x * axis[0] + side.z * axis[2]);
                if (std::fabs(dot) < .01f) continue;
                x -= axis[0] * std::copysign(s.half[k], dot);
                z -= axis[2] * std::copysign(s.half[k], dot);
            }
            for (float run : {.045f, .065f, .085f, .1f}) {
                const float tangent = std::sqrt(.25f - run * run * .81f) * sign;
                const MmlVec3 at{from[0] + along.x * run + side.x * tangent - x,
                                 from[1] - (s.center[1] - p.y),
                                 from[2] + along.z * run + side.z * tangent - z};
                if (!h->actor_teleport(m, car, &at, &dir)) continue;
                MmlHit old{}, next{};
                const auto mask = MML_WORLD_MOVING | MML_WORLD_NO_PEOPLE;
                if (h->world_sweep(m, from, to, .5f, mask, nullptr, &old) && old.actor == car &&
                    !h->world_sweep(m, to, end, .5f, mask, nullptr, &next) &&
                    GetUpClearance(h, m, car, to, .5f, .055f)) {
                    for (int j = 0; j != 3; ++j) hit[j] = old.pos[j];
                    return true;
                }
            }
        }
    }
    return false;
}
