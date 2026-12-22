// The engine passes the exact shot index, including every retry that
// excludes a rejected moving object. Keep the native loop in charge.
namespace {
MmlEngineBullets bullets{};
unsigned kExclArray, kExclCount, kExclThird, kObjFlags, kObjOwner, kPedColl;
unsigned BulletCountOffset() { return bullets.human_count; }
unsigned BulletArrayOffset() { return bullets.human_proxies; }
bool BulletHuman(void *h) { return IsPerson(h); }
bool BulletAlive(void *h) { return alive(h); }
bool BulletDead(void *p) {
    bool dead = false;
    return IsPerson(p) && attempt([&] { dead = world.alive(p) == 0; }) && dead;
}
bool BulletPart(void *human, const V3 *from, const V3 *delta, float limit) {
    return bullets.part(human, &from->x, &delta->x, limit) != 0;
}
void *oRay(void *coll, void *, const V3 *from, const V3 *delta, V3 *hit, V3 *normal, int flags) {
    return bullets.cast(coll, &from->x, &delta->x, &hit->x, &normal->x, flags);
}
bool EnsureRay(std::string *error) {
    if (EngineBulletsReady()) return true;
    *error = "native bullet binding unavailable";
    return false;
}
bool EnsureProjectileTrace(std::string *error) { return EnsureRay(error); }
}
#include "../host/projectiles.inc"

bool EngineBulletsBind(const MmlEngineBullets *api) {
    const auto *c = engine::world.collision;
    if (!api || api->size < sizeof *api || bullets.cast || !api->human_proxies || !api->human_count ||
        !api->pedestrian_proxy || !api->flags || !api->owner || !api->shot || !api->cast || !api->part ||
        !c || !c->self || !c->owners || !c->callback || !c->count) return false;
    bullets = *api;
    kExclArray = c->owners;
    kExclCount = c->count;
    kExclThird = c->callback;
    kObjFlags = api->flags;
    kObjOwner = api->owner;
    kPedColl = api->pedestrian_proxy;
    return true;
}
bool EngineBulletsReady() { return bullets.cast && engine::combatReady() && engine::world.alive; }
int BulletShapeSet(MmlMod *owner, void *human, const MmlCapsule *parts, int count, std::string *error) {
    return ShapeSet(owner, human, parts, count, error);
}
namespace {
static_assert(sizeof(MmlEngineBullet) == (sizeof(void *) == 8 ? 0x70 : 0x5C));
static_assert(offsetof(MmlEngineBullet, hit) == (sizeof(void *) == 8 ? 0x60 : 0x50));
std::vector<std::pair<const MmlEngineHit *, int>> pendingShapes;

int impactShape(MmlEngineHit &record, MmlHumanHit &hit, bool pedestrian, bool after) {
    if (!after) {
        if (pedestrian && g_last.person == record.human && hit.type == 0) hit.pos = ApiVec(g_last.at);
        return HitsShapeOf(record.human, &hit);
    }
    for (auto i = pendingShapes.begin(); i != pendingShapes.end(); ++i) {
        if (i->first == &record) {
            int shape = i->second;
            pendingShapes.erase(i);
            return shape;
        }
    }
    return 0;
}

void bulletContact(const MmlEngineBullet &shot, void *moving, const V3 &point, const V3 &normal) {
    const auto way = At(shot.way);
    const auto direction = ApiVec(Norm(way, {0,0,0}));
    MmlBulletHit contact{};
    if (moving) {
        auto *owner = bulletField<void *>(moving, kObjOwner);
        if (owner && (owner == shot.shooter || isPerson(world.type(owner)) || world.type(owner) == 19)) return;
        contact = {shot.shooter, ApiVec(point), ApiVec(normal), direction, shot.damage, owner,
                   bulletField<uint32_t>(moving, 0), moving};
    } else {
        const auto gone = At(shot.current) - At(shot.origin);
        if (!shot.hit || Dot(gone, gone) + 1.f <= Dot(way, way)) return;
        const auto kind = shot.primitive ? bulletField<uint32_t>(shot.primitive, 0) : unsigned(shot.material) << 24;
        contact = {shot.shooter, ApiVec(At(shot.point)), ApiVec(At(shot.normal)), direction,
                   shot.damage, nullptr, kind, shot.primitive};
    }
    MmlEvent event{};
    event.size = sizeof event;
    event.type = MML_EVENT_BULLET_HIT;
    event.actor = shot.shooter;
    event.bullet = &contact;
    Dispatch(event);
}

void *bulletStep(void *game, unsigned index, const float *start, const float *travel, float *point,
                 float *normal, MmlEngineBulletEnd &finish) {
    finish.distance_squared = -2.f;
    if (!EngineBulletsReady() || GetCurrentThreadId() != MainThread()) return nullptr;
    auto from = At(start), delta = At(travel);
    V3 hit{}, axis{};
    finish.distance_squared = -1.f;
    unsigned count{};
    auto *record = static_cast<MmlEngineBullet *>(bullets.shot(game, index, &count));
    auto *moving = CastProjectile(world.collision->self, nullptr, &from, &delta, &hit, &axis, 1);
    if (moving) {
        memcpy(point, &hit, sizeof hit);
        memcpy(normal, &axis, sizeof axis);
    }
    unsigned remaining{};
    if (!record || record != bullets.shot(game, index, &remaining) || count != remaining) return moving;
    MmlEngineBullet shot;
    memcpy(&shot, record, sizeof shot);
    const auto wall = shot.hit ? At(shot.point) : V3{};
    if (g_projectiles && ResolveProviders(shot.shooter, At(shot.origin), shot.damage, from, delta,
        moving ? &hit : nullptr, shot.hit ? &wall : nullptr, [&](const V3 &end, const V3 &way) {
            if (record != bullets.shot(game, index, &remaining) || count != remaining) return false;
            memcpy(record->way, &way, sizeof way);
            memcpy(record->current, &end, sizeof end);
            record->primitive = record->frame = nullptr;
            record->hit = 0;
            memcpy(finish.point, &end, sizeof end);
            finish.distance_squared = Dot(way, way);
            return true;
        })) return nullptr;
    bulletContact(shot, moving, hit, axis);
    return moving;
}
} // namespace
