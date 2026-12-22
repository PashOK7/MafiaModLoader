// Exercise the real Hf1 feedback service with an in-memory effect manager
// and a DirectInput 7 device fixture. No drivers or physical output.
#define CINTERFACE
#include "../scene.h"
#include "../force_feedback.h"
#define DIRECTINPUT_VERSION 0x0700
#include <dinput.h>
#include <cstring>

namespace {
DWORD gameThread;
using Start = bool (*)(void *, int);
Start intercepted;
int started, stopped, enumerations;
bool capable = true;
struct Effect { char pad[0x38]; int id; };
struct List { uintptr_t begin, end, cap; };
template<class T, size_t N>
List entries(T (&array)[N]) {
    const auto b = reinterpret_cast<uintptr_t>(array);
    return {b, b + sizeof array, b + sizeof array};
}
struct Manager { List idle, active; } manager;
struct Seat { char pad[16]; void *occupant; };
struct Car { char pad[8]; List seats; bool enabled, analog; } car;
struct Binding { int key; unsigned short type, axis; int device; };
struct Joystick { char pad[0x30]; IDirectInputDevice7A *dev; char gap[0x1a0]; bool acquired; };

bool nativeStart(void *, int) { ++started; return true; }
void nativeStop(void *self, int id) {
    auto &list = static_cast<Manager *>(self)->active;
    auto **first = reinterpret_cast<Effect **>(list.begin);
    auto **end = reinterpret_cast<Effect **>(list.end);
    for (auto **p = first; p < end; ++p) {
        if ((*p)->id != id) continue;
        *p = end[-1];
        list.end -= sizeof(Effect *);
        ++stopped;
        return;
    }
}

HRESULT STDMETHODCALLTYPE capabilities(IDirectInputDevice7A *, DIDEVCAPS *caps) {
    if (caps->dwSize != sizeof *caps) return E_INVALIDARG;
    caps->dwFlags = capable ? DIDC_FORCEFEEDBACK : 0;
    return S_OK;
}
HRESULT STDMETHODCALLTYPE info(IDirectInputDevice7A *, DIDEVICEINSTANCEA *out) {
    if (out->dwSize != sizeof *out) return E_INVALIDARG;
    out->guidInstance = {0x11223344, 0x5566, 0x7788, {0, 1, 2, 3, 4, 5, 6, 7}};
    std::strcpy(out->tszProductName, "Fixture wheel");
    return S_OK;
}
HRESULT STDMETHODCALLTYPE effects(IDirectInputDevice7A *, LPDIENUMEFFECTSCALLBACKA callback, void *ctx, DWORD filter) {
    ++enumerations;
    if (filter != DIEFT_ALL) return E_INVALIDARG;
    DIEFFECTINFOA e{sizeof e};
    for (auto guid : {GUID_ConstantForce, GUID_Sine, GUID_Spring, GUID_Friction, GUID{}}) {
        e.guid = guid;
        if (callback(&e, ctx) != DIENUM_CONTINUE) return E_FAIL;
    }
    return S_OK;
}
} // namespace

namespace host {
DWORD MainThread() { return gameThread; }
void Log(MmlLogLevel, const char *, const char *, ...) {}
std::string AcpToUtf8(const char *s) { return s; }
bool HookAdd(MmlMod *, uintptr_t target, void *detour, void **original, std::string *) {
    if (target != reinterpret_cast<uintptr_t>(&nativeStart) || intercepted) return false;
    *original = reinterpret_cast<void *>(target);
    intercepted = reinterpret_cast<Start>(detour);
    return true;
}
namespace engine {
MmlEngineWorld world{};
void *player() { return &gameThread; }
bool known(void *p, bool) { return p == &car; }
}
}

#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "feedback line %d: %s\n", __LINE__, #expr); return 1; } } while (0)

int main() {
    using namespace host;
    gameThread = GetCurrentThreadId();
    engine::world.vehicle = [](void *) -> void * { return &car; };
    engine::world.type = [](void *) { return MML_ACTOR_CAR; };
    int ids[] = {11, 42, 59, 71, 105};
    Effect first{{}, 11}, third{{}, 59}, fifth{{}, 105}, pedestrian{{}, 84};
    Effect *idle[] = {&third};
    Effect *active[] = {&first, &pedestrian, &fifth};
    manager = {entries(idle), entries(active)};
    Seat seats[] = {{{}, engine::player()}};
    car = {{}, entries(seats), true, true};
    Binding controls[39]{};
    controls[1] = {0, 3, 2, 0};
    controls[38] = {0, 1, 0, 15};
    IDirectInputDevice7AVtbl methods{};
    methods.GetCapabilities = capabilities;
    methods.GetDeviceInfo = info;
    methods.EnumEffects = effects;
    IDirectInputDevice7A device{&methods};
    Joystick wheel{{}, &device, {}, true};
    Joystick *hardware[] = {&wheel};
    auto devices = entries(hardware), bindings = entries(controls);
    const FeedbackSites sites{
        reinterpret_cast<void *>(&nativeStart), reinterpret_cast<void *>(&nativeStop),
        ids, &manager, &devices.begin, &bindings.begin, offsetof(Manager, active), offsetof(Effect, id),
        offsetof(Car, seats), sizeof(Seat), offsetof(Car, enabled), offsetof(Car, analog),
        offsetof(Joystick, dev), offsetof(Joystick, acquired)};
    auto *one = reinterpret_cast<MmlMod *>(&first), *two = reinterpret_cast<MmlMod *>(&third);
    CHECK(!EngineFeedbackReady() && !FfbMute(one, true));
    CHECK(EngineFeedbackBind(sites) && !EngineFeedbackBind(sites));
    MmlFfbDevice dev{sizeof dev};
    CHECK(FfbDevice(0, &dev) && dev.capable && dev.acquire_requested && enumerations == 1);
    CHECK(std::strcmp(dev.product, "Fixture wheel") == 0);
    CHECK(std::strcmp(dev.guid, "11223344-5566-7788-0001-020304050607") == 0);
    CHECK(dev.effects == (MML_FFB_CONSTANT | MML_FFB_SINE | MML_FFB_SPRING | MML_FFB_FRICTION));
    capable = false;
    CHECK(FfbDevice(0, &dev) && !dev.capable && dev.enumeration_result == S_FALSE && enumerations == 1);
    CHECK(!FfbDevice(-1, &dev) && !FfbDevice(1, &dev));
    MmlFfbState state{sizeof state};
    CHECK(FfbState(one, &state) && state.created == 21 && state.active == 17 && !state.muted);
    CHECK(state.steering_device[0] == 0 && state.steering_device[1] == -1);
    CHECK(state.has_car && state.driver_present && state.vehicle_enabled && state.direct_steering);
    CHECK(FfbMute(one, true) && FfbMute(one, true) && !FfbMute(two, true));
    CHECK(stopped == 2 && active[0] == &pedestrian);
    CHECK(FfbMute(two, false) && FfbState(two, &state) && !state.owned && state.muted);
    CHECK(intercepted && intercepted(&manager, 84) && intercepted(&car, 11));
    for (int id : ids) CHECK(!intercepted(&manager, id));
    CHECK(started == 2 && FfbState(one, &state) && state.owned && !state.active && state.blocked_starts == 5);
    CHECK(FfbMute(one, false) && intercepted(&manager, 42) && started == 3);
    CHECK(FfbMute(two, true) && FfbMute(two, false));
    manager.active.end = manager.active.begin - 1;
    CHECK(!FfbState(one, &state) && !FfbMute(one, true) && intercepted(&manager, 11));
    gameThread = 0;
    CHECK(!FfbDevice(0, &dev) && !FfbState(one, &state) && !FfbMute(one, true));
    return 0;
}
