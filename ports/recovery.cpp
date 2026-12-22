// Helpers for the shared handover in host/anims.cpp. Only this file
// interprets the recovery layout supplied by the source or Hf1 adapter.
#include "scene.h"
#include "services.h"
#include "recovery.h"
#include <algorithm>
#include <cmath>

namespace host {
namespace engine {
MmlEngineRecovery recovery{};
namespace {
void *machine(void *h, bool walker) {
    return walker ? rigField<void *>(h,recovery.walker_machine)
                  : static_cast<unsigned char *>(h) + recovery.machine;
}
void grid(void *h, const V3 &center, bool attach) {
    auto *object = static_cast<unsigned char *>(h) + recovery.collision;
    const bool insert = !rigField<void *>(object,recovery.cell);
    if (insert && !attach) return;
    rigField<V3>(object,recovery.center) = center;
    recovery.update_grid(object,insert);
    if (attach) rigField<unsigned char>(h,recovery.in_grid) = 1;
}
}
bool haveMachine(void *h, bool walker) { return machine(h,walker) != nullptr; }
bool linkedTo(void *f, void *car) {
    if (!car || !known(car,false) || world.type(car) != MML_ACTOR_CAR) return false;
    void *vehicle = world.frame(car);
    for (int i = 0; f && i < 24; ++i, f = world.parent(f))
        if (f == vehicle) return true;
    return false;
}
void setPoseRoot(void *human, bool walker, void *model, const V3 &position, const V3 &direction) {
    V3 p = position, d = direction;
    if (void *parent = world.parent(model)) {
        const float *m = world.matrix(parent);
        p = M3::Raw(m).Inverse().Apply(position - vector3(m + 12));
        d = M3::FromWorld(m).T().Apply(direction);
    }
    rigField<V3>(human, walker ? recovery.walker_pos : recovery.pos) = p;
    rigField<V3>(human, walker ? recovery.walker_dir : recovery.dir) = d;
}
void beginRecovery(void *h, bool walker, int clip, const V3 &root) {
    const auto &r = recovery;
    void *m = machine(h,walker);
    if (!m) return;
    rigField<int>(m,r.track) = rigField<int>(m,r.previous) = -1;
    if (walker) {
        auto &d = rigField<V3>(h,r.walker_dir);
        MmlPedestrian p{};
        if (!PedestrianRead(h,&p) || !p.model) return;
        if (void *parent = world.parent(p.model))
            d = M3::FromWorld(world.matrix(parent)).Apply(d);
        rigField<V3>(h,r.walker_pos) = root;
        rigField<unsigned char>(h,r.hit_wait) = 0;
        rigField<int>(h,r.wait) = 0;
        rigField<void *>(h,r.hit_car) = nullptr;
        grid(h,root + V3{0,.9f,0},true);
        rigField<int>(h,r.delay) = 2;
        rigField<int>(h,r.requested) = clip;
        rigField<int>(h,r.next) = 0;
        rigField<unsigned char>(h,r.once) = 1;
        rigField<unsigned char>(h,r.next_once) = 0;
        rigField<int>(h,r.active) = -1;
        r.start(h);
        return;
    }
    // S_anim_step has the same 20-byte, pointer-free layout in both engines.
    auto *q = static_cast<unsigned char *>(h) + r.steps;
    rigField<int>(q,0) = 1;
    rigField<int>(q,4) = clip;
    rigField<unsigned char>(q,12) = 0;
    rigField<int>(q,16) = 0;
    rigField<int>(q,20) = 3;
    rigField<int>(h,r.step) = 0;
    rigField<int>(h,r.state) = 6;
    rigField<int>(h,r.playing) = 0;
}
void rebaseRecovery(void *h, bool walker, float *matrix, const M3 &delta, const V3 &offset) {
    void *m = machine(h,walker);
    if (!m) return;
    recovery.rebase(m,matrix);
    auto &correction = rigField<V3>(m,recovery.offset);
    correction = delta.Apply(correction);
    if (walker) {
        auto &origin = rigField<V3>(h,recovery.origin);
        auto &travel = rigField<V3>(h,recovery.travel);
        origin = delta.Apply(origin) + offset;
        travel = delta.Apply(travel);
    }
}
void tickRecovery(void *h, bool walker, void *model, bool back, int clip) {
    if (poseOwnerModel(h) != model) return;
    if (walker) {
        const float *w = world.matrix(model);
        grid(h,vector3(w+12) + M3::Raw(w).Apply({0,.9f,0}),false);
    } else if (back && rigField<int>(h,recovery.playing) == clip) {
        rigField<float>(machine(h,false),recovery.lift) = 0;
    }
}
} // namespace engine

bool EngineRecoveryBind(const MmlEngineRecovery *p) {
    if (!p || p->size < sizeof *p || !p->rebase || !p->update_grid || !p->start || !p->contact) return false;
    for (const auto off : {p->pos,p->dir,p->playing,p->steps,p->step,p->state,p->machine,p->track,p->previous,
            p->offset,p->lift,p->walker_machine,p->walker_pos,p->walker_dir,p->origin,p->travel,p->wait,
            p->hit_car,p->hit_wait,p->active,p->requested,p->next,p->once,p->next_once,p->delay,p->in_grid,
            p->collision,p->cell,p->center})
        if (!off || off > 0x10000) return false;
    if (p->step != p->steps + 5 * 20 || p->offset + sizeof(V3) != p->lift) return false;
    engine::recovery = *p;
    return true;
}
bool EngineRecoveryReady() { return engine::recovery.start && EngineAnimsReady() && EngineCollisionReady(); }
int HumanVehicleContact(void *h, void *car, const float velocity[3], const float point[3]) {
    using namespace engine;
    if (!ready() || !h || !car || !velocity || !point || !EngineRecoveryReady()) return 0;
    bool ok = false;
    return attempt([&] {
        auto v = vector3(velocity);
        if (!finite(xyz(v)) || !finite(xyz(vector3(point))) || Len(v) > 500.f) return;
        std::vector<void *> cars;
        if (!collectActors(MML_ACTOR_CAR,true,cars) || std::find(cars.begin(),cars.end(),car) == cars.end()) return;
        if (PedestrianKnown(h)) {
            MmlPedestrian p{};
            if (PedestrianRead(h,&p) && p.spawned && p.model && p.health > 0)
                ok = recovery.contact(car,velocity,p.model) != 0;
        } else if (known(h,true) && (world.type(h) == MML_ACTOR_PLAYER || world.type(h) == MML_ACTOR_HUMAN) &&
                   world.alive(h) && !linkedTo(world.frame(h),car)) {
            MmlHumanHit hit{};
            hit.type = 8;
            hit.dir = xyz(v);
            hit.pos = xyz(vector3(point));
            hit.attacker = car;
            ok = apply(h,&hit);
        }
    }) && ok;
}
} // namespace host

int __cdecl mml_engine_bind_recovery(const MmlEngineRecovery *p) {
    return !host::MainThread() && host::EngineRecoveryBind(p);
}
