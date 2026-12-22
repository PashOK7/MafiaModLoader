// Both engine families produce the same SDK payloads, once the native call returns.
#pragma once
namespace host {
inline void ShotEvent(void *actor, MmlVec3 pos, MmlVec3 dir, float damage, int count) {
    MmlShot shot{actor, pos, dir, damage, count};
    MmlEvent event{};
    event.size = sizeof event;
    event.type = MML_EVENT_SHOT;
    event.actor = actor;
    event.shot = &shot;
    Dispatch(event);
}
inline void ExplosionEvent(void *source, MmlVec3 pos, float radius, float damage) {
    MmlExplosion explosion{source, pos, radius, damage};
    MmlEvent event{};
    event.size = sizeof event;
    event.type = MML_EVENT_EXPLOSION;
    event.actor = source;
    event.explosion = &explosion;
    Dispatch(event);
}
inline void CarExplodedEvent(void *car) {
    MmlEvent event{};
    event.size = sizeof event;
    event.type = MML_EVENT_CAR_EXPLODED;
    event.actor = car;
    Dispatch(event);
}
} // namespace host
