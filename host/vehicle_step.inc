// Shared selection and integration. An empty hook never replaces a game step.
// A mod owns its subscription. The bridge's timed move is considered last.
struct VHook { MmlMod *mod; MmlVehicleFn fn; void *user; };
VHook g_vhook;
unsigned g_steps, g_skipped, g_vfaults;
bool Finite(const MmlVehicleBody &b) {
    for (int i = 0; i < 3; i++) if (!std::isfinite(b.pos[i]) || !std::isfinite(b.velocity[i]) || !std::isfinite(b.turn[i])) return false;
    for (int i = 0; i < 3; i++) for (int k = 0; k < 3; k++) if (!std::isfinite(b.axes[i][k])) return false;
    return true;
}

struct StepCall { MmlVehicleStep *s; int r; };
void CallStep(void *p) {
    auto *c = static_cast<StepCall *>(p);
    c->r = g_vhook.fn(c->s, g_vhook.user);
}

// The bridge's driver (vehicle.move): a constant velocity and turn until a time.
struct Move { V3 velocity, turn; DWORD until; };
std::unordered_map<void *, Move> g_moves;
unsigned g_kinds = MML_VEHICLES_CARS;   // which vehicles the hook's mod is told of (vehicle_kinds)

// A step of `dt` made by the bridge's driver: the place moved, the axes turned (Rodrigues' rotation), kept square.
void MoveStep(const Move &m, float dt, MmlVehicleBody *b) {
    const float *vel = &m.velocity.x, *w = &m.turn.x;
    for (int i = 0; i < 3; i++) { b->pos[i] += vel[i] * dt; b->velocity[i] = vel[i]; b->turn[i] = w[i]; }
    float a = Len(m.turn) * dt;
    V3 ax[3] = {{b->axes[0][0], b->axes[0][1], b->axes[0][2]}, {b->axes[1][0], b->axes[1][1], b->axes[1][2]}, {b->axes[2][0], b->axes[2][1], b->axes[2][2]}};
    if (a > 1e-7f) {
        V3 k = m.turn * (1.0f / Len(m.turn));
        float c = std::cos(a), sn = std::sin(a);
        for (V3 &v : ax) v = v * c + Cross(k, v) * sn + k * (Dot(k, v) * (1 - c));
    }
    V3 fwd = Norm(ax[0], {0, 0, 1}), right = Norm(Cross(ax[2], fwd), {1, 0, 0}), up = Cross(fwd, right);
    const V3 rows[3] = {fwd, right, up};
    for (int i = 0; i < 3; i++) { b->axes[i][0] = rows[i].x; b->axes[i][1] = rows[i].y; b->axes[i][2] = rows[i].z; }
}

// One vehicle's step offered: the mod's hook (when it is told of this kind), then the bridge's driver. True: taken,
// s->body is where the vehicle is after it.
unsigned KindBit(int kind) { return kind == MML_VEHICLE_AIRPLANE ? MML_VEHICLES_AIRPLANES : MML_VEHICLES_CARS; }
bool StepTaken(MmlVehicleStep *s) {
    // Expiration is independent of which provider takes this particular step.
    auto it = g_moves.find(s->car);
    if (it != g_moves.end() && static_cast<int>(GetTickCount() - it->second.until) >= 0) g_moves.erase(it);
    if (g_vhook.fn && (g_kinds & KindBit(s->kind)) && ModAlive(g_vhook.mod)) {
        // Only commit the result body. A declined or faulted callback must
        // leave the original car, dt and body for the next provider.
        auto proposed = *s;
        StepCall c{&proposed, 0};
        if (!ModCall(g_vhook.mod, CallStep, &c, "its vehicle hook")) g_vfaults++;
        else if (c.r && Finite(proposed.body)) { s->body = proposed.body; return true; }
    }
    it = g_moves.find(s->car);
    if (it == g_moves.end()) return false;
    MoveStep(it->second, s->dt, &s->body);
    return true;
}
bool StepWanted(int kind) { return (g_vhook.fn && (g_kinds & KindBit(kind))) || !g_moves.empty(); }

struct FrameOffset { V3 local; bool ok; };
FrameOffset FrameShift(const float *a, const MmlVehicleBody &b) {
    FrameOffset o{};
    V3 d{a[12] - b.pos[0], a[13] - b.pos[1], a[14] - b.pos[2]};
    V3 fwd{b.axes[0][0], b.axes[0][1], b.axes[0][2]}, right{b.axes[1][0], b.axes[1][1], b.axes[1][2]}, up{b.axes[2][0], b.axes[2][1], b.axes[2][2]};
    o.local = {Dot(d, right), Dot(d, up), Dot(d, fwd)};
    o.ok = Len(o.local) < 10.0f;
    return o;
}
struct VehiclePlacement { V3 position; Q rotation; };
VehiclePlacement CarPose(const MmlVehicleBody &b, const FrameOffset &o, float *a, float *prev) {
    V3 fwd = Norm({b.axes[0][0], b.axes[0][1], b.axes[0][2]}, {0, 0, 1}), right = Norm({b.axes[1][0], b.axes[1][1], b.axes[1][2]}, {1, 0, 0}),
       up = Norm({b.axes[2][0], b.axes[2][1], b.axes[2][2]});
    V3 p = V3{b.pos[0], b.pos[1], b.pos[2]} + (o.ok ? right * o.local.x + up * o.local.y + fwd * o.local.z : V3{0, 0, 0});
    float *ai = a + 16;
    std::memcpy(prev, a, 2 * 16 * sizeof(float));
    const V3 rows[3] = {right, up, fwd};
    for (int i = 0; i < 3; i++) { a[i * 4] = rows[i].x; a[i * 4 + 1] = rows[i].y; a[i * 4 + 2] = rows[i].z; a[i * 4 + 3] = 0; }
    a[12] = p.x; a[13] = p.y; a[14] = p.z; a[15] = 1;
    const float r[3][3] = {{right.x, right.y, right.z}, {up.x, up.y, up.z}, {fwd.x, fwd.y, fwd.z}};
    for (int i = 0; i < 3; i++) { ai[i * 4] = r[0][i]; ai[i * 4 + 1] = r[1][i]; ai[i * 4 + 2] = r[2][i]; ai[i * 4 + 3] = 0; }   // (the transpose)
    ai[12] = -Dot(p, right); ai[13] = -Dot(p, up); ai[14] = -Dot(p, fwd); ai[15] = 1;
    return {p, QuatOf(M3{{right, up, fwd}})};
}

void DropVehicleHook(MmlMod *m) {
    if (g_vhook.mod == m) { g_vhook = {}; g_kinds = MML_VEHICLES_CARS; }
}

int RegisterVehicleHook(MmlMod *mod, MmlVehicleFn fn, void *user) {
    if (!fn) { DropVehicleHook(mod); return 1; }
    if (g_vhook.fn && g_vhook.mod != mod) {
        Log(MML_LOG_WARN, ModIdOf(mod), "vehicle_hook: replaces %s's", ModIdOf(g_vhook.mod));
        g_kinds = MML_VEHICLES_CARS;
    }
    g_vhook = VHook{mod, fn, user};
    return 1;
}
