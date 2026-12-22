// The native three-sphere slide and provider share a single distance limit.
// All coordinates are in world space. Only accepted planes receive TOUCH.
#pragma once
#include "mml/mml.h"
#include "mml/game/mathx.h"
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <iterator>

namespace host {
struct WalkScope {
    void *player;
    V3 approach;
    MmlPropWalkContact contacts[10];   // TestPanak2: at most ten iterations of three spheres
    unsigned count = 0;
    float nearest = FLT_MAX;
    MmlPropWalkContact selected{};

    float Closing(const MmlPropWalkContact &hit) const {
        return -(approach.x * hit.normal.x + approach.z * hit.normal.z);
    }
    void Candidate(unsigned sphere, float distance, const MmlPropWalkContact *hit) {
        if (sphere == 0) { nearest = FLT_MAX; selected = {}; }
        if (distance < nearest) {
            nearest = distance;
            selected = hit ? *hit : MmlPropWalkContact{};
        }
        // A subsequent iteration can finish on the floor. Report every
        // selected prop plane that constrained this move, once per frame.
        if (sphere != 2 || !selected.frame) return;
        for (unsigned i = 0; i < count; ++i) {
            if (contacts[i].frame != selected.frame) continue;
            if (Closing(selected) > Closing(contacts[i])) contacts[i] = selected;
            return;
        }
        if (count < std::size(contacts)) contacts[count++] = selected;
    }

    template<class Callback>
    void *sweep(unsigned sphere, void *native, float &distanceSq, const V3 *from,
                const V3 *delta, float radius, V3 *centre, V3 *normal, Callback call) {
        // C_human may keep this identity until its next movement query.
        // A static triangle header has no owner and never joins a grid.
        static uint32_t surface = 5;
        const float lengthSq = Dot(*delta, *delta);
        const float nativeDistance = native ? distanceSq : FLT_MAX;
        const float limit = native && lengthSq > 0.f ? std::sqrt(std::clamp(nativeDistance / lengthSq, 0.f, 1.f)) : 1.f;
        MmlPropWalkContact hit{player, {from->x,from->y,from->z},
                               {delta->x,delta->y,delta->z}, radius, limit};
        MmlPropPhysicsRequest request{sizeof request, MML_PROP_PHYSICS_WALK_SWEEP};
        request.walk = &hit;
        if (lengthSq > 0.f && call(request) == 1 && hit.frame && hit.fraction >= 0.f && hit.fraction < limit) {
            const V3 n{hit.normal.x,hit.normal.y,hit.normal.z};
            const float normalSq = Dot(n, n);
            if (normalSq > .99f && normalSq < 1.01f && Dot(*delta, n) < 0.f) {
                *centre = *from + *delta * hit.fraction;
                *normal = n;
                distanceSq = lengthSq * hit.fraction * hit.fraction;
                Candidate(sphere, distanceSq, &hit);
                return &surface;
            }
        }
        Candidate(sphere, nativeDistance, nullptr);
        return native;
    }

    template<class Callback>
    void notify(Callback call) {
        for (unsigned i = 0; i != count; ++i) {
            auto &hit = contacts[i];
            MmlPropPhysicsRequest request{sizeof request, MML_PROP_PHYSICS_WALK_TOUCH, hit.frame};
            request.walk = &hit;
            call(request);
        }
    }
};
} // namespace host
