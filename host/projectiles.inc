// Included from the two combat adapters within namespace host. The adapters own
// the native field layout, shot commit and the engine's collision calls.
namespace {
template<class T> T &bulletField(void *p, unsigned off) {
    return *reinterpret_cast<T *>(static_cast<unsigned char *>(p) + off);
}
bool EnsureRay(std::string *);
bool EnsureProjectileTrace(std::string *);

constexpr uint32_t kObjPerson = 0x100;
struct Shape { MmlMod *mod; void *person; bool pedestrian; std::vector<MmlCapsule> parts; V3 centre; float radius; };
std::vector<Shape> g_shapes;
struct Last { void *person; int shape; bool authoritative; V3 at; };
Last g_last;                 // the capsule the last bullet stretch was given (the Hit that follows tells it)
struct Repeat { V3 from, delta; void *obj; int n; };
Repeat g_repeat;
unsigned g_stretches, g_shapeHits, g_partMisses, g_excluded, g_repeats, g_rayFaults, g_nativeCorpseSkips;

struct ProjectileProvider {
    MmlMod *owner;
    MmlProjectileProvider callbacks;
    void *user;
    uint64_t revision;
};
using ProjectileProviders = std::vector<ProjectileProvider>;
std::shared_ptr<const ProjectileProviders> g_projectiles;
uint64_t g_projectileRevision;

bool ProviderCurrent(const std::shared_ptr<const ProjectileProviders> &snapshot, const ProjectileProvider &p) {
    return snapshot == g_projectiles || (g_projectiles && std::any_of(g_projectiles->begin(), g_projectiles->end(),
        [&](const ProjectileProvider &current) { return p.revision == current.revision; }));
}

void ProjectileRemove(MmlMod *owner) {
    if (!g_projectiles || std::none_of(g_projectiles->begin(), g_projectiles->end(),
            [&](const ProjectileProvider &p) { return p.owner == owner; })) return;
    auto providers = std::make_shared<ProjectileProviders>(*g_projectiles);
    std::erase_if(*providers, [&](const ProjectileProvider &p) { return p.owner == owner; });
    if (providers->empty()) g_projectiles.reset();
    else g_projectiles = std::move(providers);
}

bool ReplacesNative(const Shape &s) {
    return s.pedestrian ? PedestrianHealth(s.person) <= 0 : !BulletAlive(s.person);
}

V3 At(const float *p) { return {p[0], p[1], p[2]}; }

// the distance along the unit `d` from `o` to where the ray enters the capsule a-e of radius r, or -1 (exact: the
// cylinder clipped by the axis, then the end spheres)
float RayCapsule(const V3 &o, const V3 &d, const V3 &a, const V3 &e, float r) {
    V3 ba = e - a, oa = o - a;
    float baba = Dot(ba, ba), bard = Dot(ba, d), baoa = Dot(ba, oa), rdoa = Dot(d, oa), oaoa = Dot(oa, oa);
    float along = baba > 0 ? std::clamp(baoa / baba, 0.f, 1.f) : 0.f;
    V3 offset = oa - ba * along;
    if (Dot(offset, offset) <= r * r) return 0.f;
    float A = baba - bard * bard, B = baba * rdoa - baoa * bard, C = baba * oaoa - baoa * baoa - r * r * baba;
    if (A > 1e-9f) {
        float h = B * B - A * C;
        if (h < 0) return -1;
        float t = (-B - std::sqrt(h)) / A;
        float y = baoa + t * bard;
        if (t >= 0 && y > 0 && y < baba) return t;
    }
    float best = -1;
    for (const V3 &c : {a, e}) {
        V3 oc = o - c;
        float b = Dot(d, oc), cc = Dot(oc, oc) - r * r, h = b * b - cc;
        if (h < 0) continue;
        float t = -b - std::sqrt(h);
        if (t >= 0 && (best < 0 || t < best)) best = t;
    }
    return best;
}
V3 CapsuleNormal(const V3 &p, const V3 &a, const V3 &e) {
    V3 ba = e - a;
    float l2 = Dot(ba, ba);
    float h = l2 > 1e-9f ? std::min(1.0f, std::max(0.0f, Dot(p - a, ba) / l2)) : 0.0f;
    return Norm(p - (a + ba * h), {0, 1, 0});
}

// the game's own collision object of a person, as its ray test returns it for him alive; null if it is not there
void *ObjectOf(const Shape &s) {
    uint8_t *o = nullptr;
    if (s.pedestrian) {
        o = static_cast<uint8_t *>(s.person) + kPedColl;
    } else {
        int n = bulletField<int>(s.person, BulletCountOffset());
        void **arr = bulletField<void **>(s.person, BulletArrayOffset());
        if (n <= 0 || !arr || !arr[0]) return nullptr;
        o = static_cast<uint8_t *>(arr[0]);
        if (bulletField<void *>(o, kObjOwner) != s.person) return nullptr;
    }
    if (!(bulletField<uint32_t>(o, kObjFlags) & kObjPerson) || !bulletField<void *>(o, kObjOwner)) return nullptr;
    return o;
}
bool Excluded(void *coll, const void *obj) {
    int n = bulletField<int>(coll, kExclCount);
    void *const *arr = bulletField<void *const *>(coll, kExclArray);
    for (int i = 0; arr && i < n && i < 4096; i++)
        if (arr[i] == obj) return true;
    return false;
}

bool NativeCorpseObject(void *obj) {
    void *owner = bulletField<void *>(obj, kObjOwner);
    for (const Shape &s : g_shapes)
        if ((s.pedestrian ? ObjectOf(s) == obj : s.person == owner) && ReplacesNative(s)) return true;
    return false;
}

// A registered dead body's original volumes must not hide its real limbs or other objects farther down the ray.
// Retry only when the native winner is such a volume, preserving the shooter's own exclusions and restoring them
// before the bullet code continues. The native ray is still responsible for all other moving objects.
void *NativePastCorpses(void *coll, void *r, void *edx, const V3 *from, const V3 *delta, V3 *hit, V3 *normal, int flag) {
    if (!r || !NativeCorpseObject(r)) return r;
    auto &array = bulletField<void **>(coll, kExclArray);
    auto &count = bulletField<int>(coll, kExclCount);
    auto &third = bulletField<void *>(coll, kExclThird);
    void **saved = array;
    int savedCount = count;
    auto savedThird = third;
    void *excluded[256];
    if (savedCount < 0 || savedCount >= 256 || (savedCount && !saved)) return r;
    if (savedCount) memcpy(excluded, saved, savedCount * sizeof(void *));
    int n = savedCount;
    __try {
        do {
            if (n == 256 || std::find(excluded, excluded + n, r) != excluded + n) { r = nullptr; break; }
            excluded[n++] = r;
            array = excluded;
            count = n;
            g_nativeCorpseSkips++;
            r = oRay(coll, edx, from, delta, hit, normal, flag);
        } while (r && NativeCorpseObject(r));
    } __finally {
        array = saved;
        count = savedCount;
        third = savedThird;
    }
    return r;
}

void *Bullet(void *coll, void *r, void *edx, const V3 *from, const V3 *delta, V3 *hit, V3 *normal, int flag) {
    g_stretches++;
    float len = Len(*delta);
    if (len < 1e-5f) return r;
    r = NativePastCorpses(coll, r, edx, from, delta, hit, normal, flag);
    V3 dir = *delta * (1.0f / len);
    float bestT = r ? std::min(len, Dot(*hit - *from, dir)) : len;
    const Shape *best = nullptr;
    void *bestObj = nullptr;
    int bestPart = -1;
    V3 bestN{0, 1, 0};
    for (const Shape &s : g_shapes) {
        float tc = std::min(len, std::max(0.0f, Dot(s.centre - *from, dir)));
        if (Len(*from + dir * tc - s.centre) > s.radius) continue;
        void *obj = ObjectOf(s);
        if (!obj) continue;
        if (Excluded(coll, obj)) { g_excluded++; continue; }   // this bullet has gone through him already
        for (size_t k = 0; k < s.parts.size(); k++) {
            const MmlCapsule &c = s.parts[k];
            float t = RayCapsule(*from, dir, At(c.a), At(c.b), c.radius);
            if (t < 0 || t >= bestT) continue;
            bestT = t;
            bestN = CapsuleNormal(*from + dir * t, At(c.a), At(c.b));
            best = &s;
            bestObj = obj;
            bestPart = static_cast<int>(k);
        }
    }
    if (!best) return r;
    bool authoritative = ReplacesNative(*best);
    // For living actors preserve the native part test. Move its limit inside the capsule, never beyond the blocker.
    // The point given is the ray's nearest to the capsule's axis (inside the body, not its skin): the bullets' tick
    // asks the person's part test again with the length to the point it is given (bulletsTick's humanBoneRayTest
    // call: |hit - from|^2), and a capsule fatter than the part's own volume put the skin's point before the part,
    // so the game dropped the hit (seen 2026-10-21: a shape hit and no Hit). Never past what the game found.
    if (!authoritative) {
        const MmlCapsule &c = best->parts[bestPart];
        V3 a = At(c.a), u = At(c.b) - a, w = *from - a;
        float uu = Dot(u, u), du = Dot(dir, u), dw = Dot(dir, w), uw = Dot(u, w), den = uu - du * du;
        float t = den > 1e-9f ? (du * uw - uu * dw) / den : bestT;
        float until = std::min(r ? Dot(*hit - *from, dir) - 0.01f : len, bestT + 2 * c.radius);
        bestT = std::max(bestT, std::min(t, until));
    }
    bool same = g_repeat.obj == bestObj && !memcmp(&g_repeat.from, from, sizeof *from) && !memcmp(&g_repeat.delta, delta, sizeof *delta);
    g_repeat = {*from, *delta, bestObj, same ? g_repeat.n + 1 : 1};
    if (g_repeat.n > 4) { g_repeats++; return r; }
    if (!authoritative && !best->pedestrian) {
        // the game's own part test, as the bullets' tick asks it after a hit (to the point given): no part, no hit
        if (!BulletPart(best->person, from, delta, bestT * bestT)) {
            g_partMisses++;
            return r;
        }
    }
    *hit = *from + dir * bestT;
    *normal = bestN;
    g_last = {best->person, bestPart + 1, authoritative, *hit};
    g_shapeHits++;
    return bestObj;
}

void *SafeBullet(void *coll, void *r, void *edx, const V3 *from, const V3 *delta, V3 *hit, V3 *normal, int flag) {
    V3 h0{}, n0{};
    if (r) { h0 = *hit; n0 = *normal; }
    __try {
        return Bullet(coll, r, edx, from, delta, hit, normal, flag);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *hit = h0;
        *normal = n0;
        g_rayFaults++;
        return r;
    }
}

struct ExcludeCall {
    const ProjectileProvider &provider;
    void **objects;
    int capacity, count;
};
void ExcludeProjectile(void *data) {
    auto &call = *static_cast<ExcludeCall *>(data);
    call.count = call.provider.callbacks.exclude(call.objects, call.capacity, call.provider.user);
}

int ProjectileExclusions(void **objects, int count, int capacity) {
    const auto snapshot = g_projectiles;
    if (!snapshot) return count;
    void *added[256];
    for (const auto &p : *snapshot) {
        const int room = capacity - count;
        if (!room) break;
        if (!p.callbacks.exclude || !ProviderCurrent(snapshot, p)) continue;
        ExcludeCall call{p, added, room, 0};
        std::fill_n(added, room, nullptr);
        if (!ModCall(p.owner, ExcludeProjectile, &call, "its projectile exclusions") ||
            call.count < 0 || call.count > room) continue;
        for (int i = 0; i < call.count; ++i)
            if (added[i] && std::find(objects, objects + count, added[i]) == objects + count)
                objects[count++] = added[i];
    }
    return count;
}

void *CastProjectile(void *coll, void *edx, const V3 *from, const V3 *delta, V3 *hit, V3 *normal, int flag) {
    // Stepping a bullet always arrives with the engine's own shooter exclusions in place.
    void **saved = bulletField<void **>(coll, kExclArray);
    const int count = bulletField<int>(coll, kExclCount);
    auto mode = bulletField<void *>(coll, kExclThird);
    void *objects[256];
    int extended = count;
    if (g_projectiles && count >= 0 && count < 256 && (count == 0 || saved)) {
        if (count) memcpy(objects, saved, count * sizeof(void *));
        extended = ProjectileExclusions(objects, count, 256);
    }
    if (extended != count) {
        bulletField<void **>(coll, kExclArray) = objects;
        bulletField<int>(coll, kExclCount) = extended;
    }
    void *r = nullptr;
    __try {
        r = oRay(coll, edx, from, delta, hit, normal, flag);
        g_last = {};
        if (!g_shapes.empty() && from && delta && hit && normal) r = SafeBullet(coll, r, edx, from, delta, hit, normal, flag);
    } __finally {
        if (extended != count) {
            bulletField<void **>(coll, kExclArray) = saved;
            bulletField<int>(coll, kExclCount) = count;
            bulletField<void *>(coll, kExclThird) = mode;
        }
    }
    return r;
}
struct ProjectileCall {
    const ProjectileProvider &provider;
    const MmlProjectileSegment &segment;
    MmlProjectileHit hit{};
    bool impact;
    int answer{};
    void *person{};
    bool pedestrian{};
    MmlHumanHit humanHit{};
};
ProjectileCall *g_projectileImpact;
void InvokeProjectile(void *data) {
    auto &c = *static_cast<ProjectileCall *>(data);
    c.answer = c.impact ? c.provider.callbacks.impact(&c.segment, &c.hit, c.provider.user) :
                         c.provider.callbacks.query(&c.segment, &c.hit, c.provider.user);
}

MmlVec3 ApiVec(V3 v) { return {v.x, v.y, v.z}; }

// The adapter validates that the same shot still exists before committing
// the provider result. It also writes the native loop's local endpoint.
template<class Commit>
bool ResolveProviders(void *shooter, const V3 &origin, float damage, const V3 &from, const V3 &delta,
                      const V3 *nativeHit, const V3 *staticHit, const Commit &commit) {
    const auto snapshot = g_projectiles;
    if (!snapshot) return false;
    const float length = Len(delta);
    if (!(length > 0.0001f && damage > 0 && std::isfinite(length) && std::isfinite(damage))) return false;
    const V3 axis = delta * (1.f / length);
    float limit = nativeHit ? std::min(length, Dot(*nativeHit - from, axis)) : length;
    if (staticHit) limit = std::min(limit, Dot(*staticHit - from, axis));
    if (!(limit > 0)) return false;
    const MmlProjectileSegment segment{sizeof(MmlProjectileSegment), shooter, ApiVec(origin), ApiVec(from),
                                       ApiVec(axis), limit, damage};
    const ProjectileProvider *winner = nullptr;
    MmlProjectileHit closest{limit};
    for (const auto &p : *snapshot) {
        if (!ProviderCurrent(snapshot, p)) continue;
        ProjectileCall query{p, segment, {limit}, false};
        if (ModCall(p.owner, InvokeProjectile, &query, "its projectile query") && query.answer &&
            query.hit.distance >= 0 && query.hit.distance < closest.distance) {
            closest = query.hit;
            winner = &p;
        }
    }
    if (!winner || !ProviderCurrent(snapshot, *winner)) return false;
    ProjectileCall impact{*winner, segment, closest, true};
    auto *previous = g_projectileImpact;
    g_projectileImpact = &impact;
    const bool handled = ModCall(winner->owner, InvokeProjectile, &impact, "its projectile impact") && impact.answer;
    g_projectileImpact = previous;
    if (!handled || !ProviderCurrent(snapshot, *winner)) return false;
    const V3 point = from + axis * closest.distance;
    if (!commit(point, point - origin)) return false;
    g_last = {};
    if (impact.person && (impact.pedestrian ? PedestrianKnown(impact.person) : BulletHuman(impact.person))) {
        MmlEvent ev{};
        ev.size = sizeof ev;
        ev.type = impact.pedestrian ? MML_EVENT_PEDESTRIAN_HIT : MML_EVENT_HUMAN_HIT;
        ev.actor = impact.person;
        if (impact.pedestrian) {
            MmlPedestrianState state{sizeof(MmlPedestrianState)};
            if (PedestrianState(impact.person, &state)) ev.other = state.ped.model;
        }
        ev.hit = &impact.humanHit;
        Dispatch(ev);
    }
    return true;
}

// a person's capsules set (count 0: taken away); one set a person, the last mod's
bool ShapeSet(MmlMod *mod, void *person, const MmlCapsule *parts, int count, std::string *err) {
    const bool external = count == MML_BULLET_EXTERNAL_SHAPE && !parts;
    if (!count) {
        std::erase_if(g_shapes, [&](const Shape &s) { return s.person == person && s.mod == mod; });
        return true;
    }
    if (!external && (count < 0 || !parts)) { *err = "invalid capsule array"; return false; }
    bool ped = PedestrianKnown(person);
    if (!ped && !BulletHuman(person)) { *err = "neither a person (humans_list) nor a traffic pedestrian (pedestrians_list)"; return false; }
    if (count > 64) { *err = "64 capsules a person at most"; return false; }
    for (int i = 0; i < count; ++i) {
        const auto &part = parts[i];
        if (!std::isfinite(part.radius) || part.radius < 0 ||
            !std::isfinite(Len(At(part.a))) || !std::isfinite(Len(At(part.b)))) {
            *err = "invalid capsule";
            return false;
        }
    }
    if (!EnsureRay(err)) return false;
    std::erase_if(g_shapes, [&](const Shape &s) { return s.person == person; });
    if (external) {
        g_shapes.push_back({mod, person, ped, {}, {}, 0.f});
        return true;
    }
    Shape s{mod, person, ped, std::vector<MmlCapsule>(parts, parts + count), {0, 0, 0}, 0};
    V3 lo = At(parts[0].a), hi = lo;
    for (const MmlCapsule &c : s.parts)
        for (const float *p : {c.a, c.b}) {
            lo = {std::min(lo.x, p[0]), std::min(lo.y, p[1]), std::min(lo.z, p[2])};
            hi = {std::max(hi.x, p[0]), std::max(hi.y, p[1]), std::max(hi.z, p[2])};
        }
    s.centre = (lo + hi) * 0.5f;
    float rmax = 0;
    for (const MmlCapsule &c : s.parts) rmax = std::max(rmax, c.radius);
    s.radius = Len(hi - s.centre) + rmax;
    g_shapes.push_back(std::move(s));
    return true;
}
} // namespace

int HitsShapeOf(void *person, MmlHumanHit *hit) {
    if (!person || g_last.person != person || hit->type != 0 ||
        Len(V3{hit->pos.x, hit->pos.y, hit->pos.z} - g_last.at) > 0.002f) return 0;
    int shape = g_last.shape;
    if (g_last.authoritative) hit->part = 0;
    g_last = {};
    return shape;
}

int ProjectileTrace(MmlMod *mod, const MmlProjectileProvider *provider, void *user, std::string *error) {
    if (!provider) { ProjectileRemove(mod); return 1; }
    if (provider->size < sizeof *provider || !provider->query || !provider->impact) {
        *error = "missing projectile callbacks";
        return 0;
    }
    if (!EnsureProjectileTrace(error)) return 0;
    auto providers = g_projectiles ? std::make_shared<ProjectileProviders>(*g_projectiles) :
                                     std::make_shared<ProjectileProviders>();
    auto existing = std::find_if(providers->begin(), providers->end(),
        [&](const ProjectileProvider &p) { return p.owner == mod; });
    const ProjectileProvider next{mod, *provider, user, ++g_projectileRevision};
    if (existing == providers->end()) providers->push_back(next);
    else *existing = next;
    g_projectiles = std::move(providers);
    return 1;
}

int ProjectileHumanHit(MmlMod *mod, const MmlProjectileSegment *segment, void *person, int shape, MmlHumanHit *hit) {
    if (GetCurrentThreadId() != MainThread() || !segment || !person || !hit) return -1;
    auto *impact = g_projectileImpact;
    if (!impact || impact->provider.owner != mod || &impact->segment != segment || impact->person) return -1;
    const auto claim = std::find_if(g_shapes.begin(), g_shapes.end(), [&](const Shape &entry) {
        return entry.mod == mod && entry.person == person && entry.parts.empty();
    });
    if (claim == g_shapes.end()) return -1;
    const bool pedestrian = claim->pedestrian;
    if (pedestrian) {
        if (!PedestrianKnown(person) || PedestrianHealth(person) > 0) return -1;
    } else if (!BulletDead(person)) return -1;
    const V3 direction{segment->direction.x, segment->direction.y, segment->direction.z};
    const V3 from{segment->from.x, segment->from.y, segment->from.z};
    impact->person = person;
    impact->pedestrian = pedestrian;
    auto &contact = impact->humanHit;
    contact.dir = segment->direction;
    contact.pos = ApiVec(from + direction * impact->hit.distance);
    contact.damage = segment->damage;
    contact.attacker = segment->shooter;
    contact.shape = std::max(0, shape);
    const bool filtered = HitsFilter(person, pedestrian, &contact, mod);
    contact.taken = 1;
    *hit = contact;
    return filtered ? 0 : 1;
}
