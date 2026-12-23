// Driver transmission control. Run inside C_player::AI_drive, after input
// sampling and before the next vehicle solve. Keep the native shift state
// machine, including the damage, over-rev and engagement checks.
#include "host.h"
#include "json.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace host {
namespace {
constexpr unsigned selectorMask = MML_GEARBOX_GEAR | MML_GEARBOX_MANUAL | MML_GEARBOX_AUTOMATIC;
GearboxNative engine{};
void *routed;
NativeDrive original;
bool installed, dispatching;

struct Request {
    uint64_t id;
    MmlMod *owner; // nullptr is the diagnostic bridge
    int priority;
    void *car;     // held requests are bound to a single drive
    MmlGearboxControl control;
    MmlGearboxFn provider;
    void *user;
};
std::vector<Request> requests;
uint64_t sequence;

struct Applied {
    void *player, *car;
    uint64_t selector, clutch;
    unsigned flags;
    int target, result;
    float pedal;
    unsigned char savedAuto, writtenAuto;
    float savedLimit, writtenLimit;
};
Applied active{};

void *DriverCar(void *player) {
    int seat = -1;
    auto *car = player ? RoadSeatOf(player, &seat) : nullptr;
    return seat == 0 ? car : nullptr;
}

unsigned char *Vehicle(void *car) { return static_cast<unsigned char *>(car) + engine.vehicle; }
float Limit(void *car) {
    float x;
    std::memcpy(&x, Vehicle(car) + engine.clutchValue, sizeof x);
    return x;
}

bool Sample(void *car, MmlGearboxState &state) {
    state = {};
    state.size = sizeof state;
    state.drive.size = sizeof state.drive;
    if (!car || !CarDriveState(car, &state.drive)) return false;
    state.automatic = Vehicle(car)[engine.automatic] != 0;
    state.clutch_limit = Limit(car);
    if (car == active.car) {
        state.flags = active.flags;
        state.target = active.target;
        state.result = active.result;
        state.pedal = active.pedal;
    }
    return true;
}

bool Valid(const MmlGearboxControl &c, int maxGear) {
    if (c.size < sizeof c || !c.flags || (c.flags & ~(selectorMask | MML_GEARBOX_CLUTCH))) return false;
    const unsigned mode = c.flags & selectorMask;
    if (mode & (mode - 1)) return false;
    if (mode == MML_GEARBOX_GEAR && (c.gear < -1 || c.gear > maxGear)) return false;
    return !(c.flags & MML_GEARBOX_CLUTCH) || (c.pedal >= 0.f && c.pedal <= 1.f);
}

// Only undo values we still own. Never rewind a shift or change the ratio
// currently transmitting torque. The pedal baseline is resampled each drive.
void Restore(bool selector, bool clutch) {
    selector = selector && active.selector;
    clutch = clutch && active.clutch;
    if (!selector && !clutch) return;
    MmlCarDriveState d{sizeof d};
    if (active.car && CarDriveState(active.car, &d)) {
        auto *v = Vehicle(active.car);
        if (selector && v[engine.automatic] == active.writtenAuto)
            v[engine.automatic] = active.savedAuto;
        if (clutch && Limit(active.car) == active.writtenLimit)
            std::memcpy(v + engine.clutchValue, &active.savedLimit, sizeof active.savedLimit);
    }
    if (selector) {
        active.selector = 0;
        active.flags &= ~selectorMask;
        active.target = active.result = 0;
    }
    if (clutch) {
        active.clutch = 0;
        active.flags &= ~MML_GEARBOX_CLUTCH;
        active.pedal = 0.f;
    }
}

void Compact() {
    if (dispatching) return; // a fault in a provider can revoke it during iteration
    requests.erase(std::remove_if(requests.begin(), requests.end(),
        [](const Request &r) { return !r.id; }), requests.end());
    if (requests.empty()) active = {};
}

void EndDrive(bool restore) {
    if (restore) Restore(true, true);
    active = {};
    for (auto &r : requests) if (r.car) r.id = 0;
    Compact();
}

void Track(void *player, void *car) {
    if (active.car == car && active.player == player) return;
    if (active.car) EndDrive(true);
    active.car = car;
    active.player = player;
}

void Replace(Request r) {
    for (auto &old : requests) if (old.owner == r.owner) {
        r.id = old.id;
        if (!r.provider) Restore(old.id == active.selector && !(r.control.flags & selectorMask),
                                 old.id == active.clutch && !(r.control.flags & MML_GEARBOX_CLUTCH));
        old = r;
        return;
    }
    r.id = ++sequence;
    requests.push_back(r);
}

struct Contribution {
    // Registration and compaction are blocked during dispatch. A nested
    // fault can still clear an id between collection and application.
    const Request *source = nullptr;
    MmlGearboxControl control{};
    uint64_t id() const { return source ? source->id : 0; }
    void offer(const Request &r, const MmlGearboxControl &c) {
        if (!id() || r.priority > source->priority) {
            source = &r;
            control = c;
        }
    }
};

struct Call {
    MmlGearboxFn fn;
    void *user, *car;
    unsigned elapsed;
    const MmlGearboxState *state;
    MmlGearboxControl out{sizeof out};
    int used = 0;
};

void Collect(void *car, unsigned elapsed, const MmlGearboxState &state, Contribution &mode, Contribution &clutch) {
    for (auto &r : requests) {
        if (!r.id || (r.car && r.car != car)) continue;
        auto c = r.control;
        if (r.provider) {
            Call call{r.provider, r.user, car, elapsed, &state};
            if (!ModCall(r.owner, [](void *p) {
                    auto &s = *static_cast<Call *>(p);
                    s.used = s.fn(s.car, s.elapsed, s.state, &s.out, s.user);
                }, &call, "car_gearbox_provider") || !r.id || !call.used) continue;
            c = call.out;
        }
        if (!Valid(c, state.drive.gear_max)) continue;
        if (c.flags & selectorMask) mode.offer(r, c);
        if (c.flags & MML_GEARBOX_CLUTCH) clutch.offer(r, c);
    }
}

// These are exactly the primary/secondary up, down and mode edges read by
// AI_drive on all three adapters. The input API continues to see the originals.
struct Edges {
    float *pressed;
    float shift[4], mode;
    bool direct;
    Edges(float *p, bool select, bool hold) : pressed(select ? p : nullptr), direct(hold) {
        if (!pressed) return;
        mode = pressed[57];
        pressed[57] = 0;
        if (direct) {
            std::copy_n(pressed + 45, 4, shift);
            std::fill_n(pressed + 45, 4, 0.f);
        }
    }
    ~Edges() {
        if (!pressed) return;
        pressed[57] = mode;
        if (direct) std::copy_n(shift, 4, pressed + 45);
    }
};

void Select(void *car, const Contribution &mode, const MmlCarDriveState &before) {
    auto *v = Vehicle(car);
    if (!active.selector) active.savedAuto = v[engine.automatic];
    active.selector = mode.id();
    active.flags = (active.flags & ~selectorMask) | (mode.control.flags & selectorMask);
    active.writtenAuto = (mode.control.flags & MML_GEARBOX_AUTOMATIC) != 0;
    v[engine.automatic] = active.writtenAuto;
    active.result = active.target = 0;
    if (!(active.flags & MML_GEARBOX_GEAR)) return;
    active.target = mode.control.gear;
    bool accepted = before.gear == active.target;
    if (!accepted && engine.select(v, active.target)) {
        // A broken gearbox may return success without changing wanted_gear.
        MmlCarDriveState after{sizeof after};
        accepted = CarDriveState(car, &after) && after.gear == active.target;
    }
    if (active.car == car && mode.id())
        active.result = accepted ? MML_GEARBOX_ACCEPTED : MML_GEARBOX_REFUSED;
}

void ApplyPedal(void *car, const Contribution &clutch) {
    // Let the game first process both native bindings and their stickiness.
    // Replace only the resulting limit, through its normal response curve.
    const float baseline = Limit(car);
    if (!engine.clutch(Vehicle(car), 1.f - clutch.control.pedal)) {
        Restore(false, true);
        return;
    }
    active.clutch = clutch.id();
    active.flags |= MML_GEARBOX_CLUTCH;
    active.pedal = clutch.control.pedal;
    active.savedLimit = baseline;
    active.writtenLimit = Limit(car);
}

#ifdef _WIN64
void Detour(void *player, unsigned ms, float *held, float *pressed) {
#else
void __fastcall Detour(void *player, void *, unsigned ms, float *held, float *pressed) {
#endif
    GearboxDrive(player, ms, held, pressed, original);
}

} // namespace

void GearboxRouted(void *drive) { routed = drive; }

bool GearboxInstall() {
    if (installed) return true;
    engine = GearboxAdapter();
    if (!engine.drive || !engine.vehicle || !engine.automatic || !engine.clutchValue ||
        !engine.select || !engine.clutch) return false;
    std::string err;
    if (routed != engine.drive && !HookAdd(nullptr, reinterpret_cast<uintptr_t>(engine.drive),
            reinterpret_cast<void *>(&Detour), reinterpret_cast<void **>(&original), &err)) {
        HWARN("Player transmission unavailable (%s)", err.c_str());
        return false;
    }
    installed = true;
    return true;
}

void GearboxDrive(void *driver, unsigned elapsed, float *held, float *pressed, NativeDrive next) {
    if (requests.empty() || dispatching || !held || !pressed || GetCurrentThreadId() != MainThread() ||
        !driver || driver != HumanPlayer() || MissionState() == MML_MISSION_PAUSED)
        return next(driver, elapsed, held, pressed);

    auto *car = DriverCar(driver);
    MmlGearboxState state{};
    if (!Sample(car, state)) {
        EndDrive(true);
        return next(driver, elapsed, held, pressed);
    }
    Track(driver, car);
    dispatching = true;
    struct Finish { ~Finish() { dispatching = false; Compact(); } } finish;
    Contribution mode, clutch;
    Collect(car, elapsed, state, mode, clutch);
    if (active.car != car || DriverCar(driver) != car) return next(driver, elapsed, held, pressed);
    Restore(!mode.id(), !clutch.id());
    if (mode.id()) Select(car, mode, state.drive);
    {
        Edges edges(pressed, mode.id() != 0, (mode.control.flags & MML_GEARBOX_GEAR) != 0);
        next(driver, elapsed, held, pressed);
    }
    if (clutch.id() && active.car == car && DriverCar(driver) == car) ApplyPedal(car, clutch);
}

int GearboxState(void *car, MmlGearboxState *out) {
    return installed && GetCurrentThreadId() == MainThread() && out && out->size >= sizeof *out &&
           car && DriverCar(HumanPlayer()) == car && Sample(car, *out);
}

int GearboxSet(MmlMod *owner, void *car, int priority, const MmlGearboxControl *control) {
    if (!installed || GetCurrentThreadId() != MainThread() || dispatching) return 0;
    if (!control) { GearboxModGone(owner); return 1; }
    MmlGearboxState state{sizeof state};
    if (!GearboxState(car, &state) || !Valid(*control, state.drive.gear_max)) return 0;
    Track(HumanPlayer(), car);
    Replace({0, owner, priority, car, *control, nullptr, nullptr});
    return 1;
}

int GearboxProvider(MmlMod *owner, int priority, MmlGearboxFn fn, void *user) {
    if (!installed || GetCurrentThreadId() != MainThread() || dispatching || !owner) return 0;
    if (!fn) { GearboxModGone(owner); return 1; }
    Replace({0, owner, priority, nullptr, {}, fn, user});
    return 1;
}

void GearboxModGone(MmlMod *owner) {
    for (auto &r : requests) if (r.id && r.owner == owner) {
        Restore(active.selector == r.id, active.clutch == r.id);
        r.id = 0;
    }
    Compact();
}

void GearboxTick() {
    if (!active.car) return;
    auto *player = HumanPlayer();
    if (active.player != player || active.car != DriverCar(player)) EndDrive(true);
}

void GearboxActorGone(void *actor) {
    if (actor && (active.car == actor || active.player == actor)) EndDrive(actor != active.car);
}
void GearboxMissionClose() { EndDrive(true); }

// The bridge has a single independent owner. A successful set reports
// submission only. A later state sample reports the driver's decision.
bool GearboxMethod(const std::string &method, const std::string &paramsJson, std::string *reply) {
    using json = nlohmann::json;
    auto fail = [&](const char *why) { *reply = method + " " + why; return false; };
    if (!installed || GetCurrentThreadId() != MainThread()) return fail("unavailable");
    try {
        if (method == "gearbox.release") {
            if (!GearboxSet(nullptr, nullptr, 0, nullptr)) return fail("busy");
            *reply = R"({"released":true})";
            return true;
        }
        auto p = paramsJson.empty() ? json::object() : json::parse(paramsJson);
        if (!p.is_object()) return fail("expected an object");
        if (method != "gearbox.state" && method != "gearbox.set") return fail("unknown method");
        auto *car = DriverCar(HumanPlayer());
        if (!car) return fail("the player is not driving a car");
        if (p.contains("car")) {
            void *expected = nullptr;
            std::string err;
            if (!p["car"].is_string() || !ParseActor(p["car"].get<std::string>(), &expected, &err) || expected != car)
                return fail("expected the current driver car");
        }
        if (method == "gearbox.set") {
            auto integer = [](const json &n) {
                return n.is_number_integer() && n.get<double>() >= std::numeric_limits<int>::min() &&
                       n.get<double>() <= std::numeric_limits<int>::max();
            };
            MmlGearboxControl c{sizeof c};
            if (p.contains("gear")) {
                if (!integer(p["gear"])) return fail("expected an integer gear");
                c.flags |= MML_GEARBOX_GEAR;
                c.gear = p["gear"].get<int>();
            }
            if (p.contains("automatic")) {
                if (!p["automatic"].is_boolean() || c.flags) return fail("specify either gear or a boolean automatic");
                c.flags |= p["automatic"].get<bool>() ? MML_GEARBOX_AUTOMATIC : MML_GEARBOX_MANUAL;
            }
            if (p.contains("pedal")) {
                if (!p["pedal"].is_number() || p["pedal"].get<double>() < 0 || p["pedal"].get<double>() > 1)
                    return fail("expected pedal in [0,1]");
                c.flags |= MML_GEARBOX_CLUTCH;
                c.pedal = p["pedal"].get<float>();
            }
            if (p.contains("priority") && !integer(p["priority"])) return fail("expected integer priority");
            if (!GearboxSet(nullptr, car, p.value("priority", 0), &c)) return fail("invalid or unsupported request");
            *reply = R"({"queued":true})";
            return true;
        }
        MmlGearboxState s{sizeof s};
        if (!GearboxState(car, &s)) return fail("no live driveline");
        auto owner = [](uint64_t id) -> const char * {
            for (const auto &r : requests) if (r.id && r.id == id) return r.owner ? ModIdOf(r.owner) : "bridge";
            return "none";
        };
        char addr[32];
        snprintf(addr, sizeof addr, "0x%p", car);
        const auto &d = s.drive;
        *reply = json{{"car", addr}, {"gear", d.gear}, {"effective_gear", d.gear_effective}, {"gear_max", d.gear_max},
            {"automatic", s.automatic != 0}, {"clutch", d.clutch}, {"clutch_limit", s.clutch_limit},
            {"rpm", d.rpm}, {"rpm_max", d.rpm_max}, {"speed", d.speed}, {"flags", s.flags},
            {"selector_owner", owner(active.selector)}, {"clutch_owner", owner(active.clutch)},
            {"target", s.flags & MML_GEARBOX_GEAR ? json(s.target) : json(nullptr)},
            {"pedal", s.flags & MML_GEARBOX_CLUTCH ? json(s.pedal) : json(nullptr)},
            {"result", s.result == MML_GEARBOX_ACCEPTED ? "accepted" :
                       s.result == MML_GEARBOX_REFUSED ? "refused" : "idle"}}
            .dump(-1, ' ', false, json::error_handler_t::replace);
        return true;
    } catch (const std::exception &e) { return fail(e.what()); }
}
} // namespace host
