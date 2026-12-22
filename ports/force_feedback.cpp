// The Hf1 manager owns both effect vectors. Only suppress the car's five
// effects. Human and unrelated joystick effects continue to use Start.
#include "force_feedback.h"
#include "scene.h"
#include "ffb_device.h"
#include <cstring>

namespace host {
namespace {
FeedbackSites sites{};
using Start = bool (*)(void *, int);
using Stop = void (*)(void *, int);
Start original;
MmlMod *owner;
uint32_t blocked;

template<class T> T read(const void *p, size_t offset) {
    T value;
    std::memcpy(&value, static_cast<const unsigned char *>(p) + offset, sizeof value);
    return value;
}

struct Span {
    uintptr_t begin, end, cap;
    bool valid(size_t stride, size_t limit) const {
        return begin <= end && end <= cap && (begin || !cap) && (end - begin) % stride == 0 &&
               (end - begin) / stride <= limit;
    }
    const void *at(size_t index, size_t stride) const {
        return index < (end - begin) / stride ? reinterpret_cast<void *>(begin + index * stride) : nullptr;
    }
};

int slot(int id) {
    if (id >= 0)
        for (int i = 0; i < 5; ++i)
            if (sites.effects[i] == id) return i;
    return -1;
}

bool start(void *manager, int id) {
    if (owner && manager == sites.manager && slot(id) >= 0) {
        ++blocked;
        return false;
    }
    return original(manager, id);
}

bool effectMask(size_t offset, uint32_t &out) {
    const auto list = read<Span>(sites.manager, offset);
    if (!list.valid(sizeof(void *), 1024)) return false;
    out = 0;
    for (uintptr_t cursor = list.begin; cursor < list.end; cursor += sizeof(void *)) {
        auto *e = *reinterpret_cast<void *const *>(cursor);
        if (!e) continue;
        const int bit = slot(read<int>(e, sites.id));
        if (bit >= 0) out |= 1u << bit;
    }
    return true;
}

int joystick(unsigned index) {
    const auto list = read<Span>(sites.bindings, 0);
    if (!list.valid(12, 4096)) return -1;
    auto *binding = list.at(index, 12);
    return binding && read<unsigned short>(binding, 4) == 3 ? read<int>(binding, 8) : -1;
}
} // namespace

bool EngineFeedbackBind(const FeedbackSites &s) {
    if (sites.start || !s.start || !s.stop || !s.manager || !s.effects || !s.joysticks || !s.bindings ||
        s.active != sizeof(Span) || !s.id || !s.seats || s.stride < 24 || !s.enabled ||
        !s.analog || !s.device || !s.acquired) return false;
    sites = s;
    return true;
}
bool EngineFeedbackReady() { return sites.start != nullptr; }

int FfbMute(MmlMod *mod, bool enable) {
    if (!mod || GetCurrentThreadId() != MainThread()) return 0;
    if (!enable) {
        if (owner == mod) owner = nullptr;
        return 1;
    }
    if (owner) return owner == mod;
    if (!EngineFeedbackReady()) return 0;
    if (!original) {
        std::string reason;
        if (!HookAdd(nullptr, reinterpret_cast<uintptr_t>(sites.start), reinterpret_cast<void *>(&start),
                     reinterpret_cast<void **>(&original), &reason)) {
            HWARN("vehicle FFB: %s", reason.c_str());
            return 0;
        }
    }
    uint32_t active = 0;
    bool stopped = false;
    if (engine::attempt([&] {
        if (!effectMask(sites.active, active)) return;
        owner = mod;
        for (int i = 0; i < 5; ++i)
            if (active & (1u << i)) reinterpret_cast<Stop>(sites.stop)(sites.manager, sites.effects[i]);
        stopped = effectMask(sites.active, active) && active == 0;
    }) && stopped) return 1;
    owner = nullptr;
    return 0;
}

int FfbState(MmlMod *mod, MmlFfbState *out) {
    if (!EngineFeedbackReady() || GetCurrentThreadId() != MainThread() || !out || out->size < sizeof *out) return 0;
    MmlFfbState s{sizeof s};
    bool ok = false;
    if (!engine::attempt([&] {
        if (!effectMask(0, s.created) || !effectMask(sites.active, s.active)) return;
        s.created |= s.active;
        s.muted = owner != nullptr;
        s.owned = owner && owner == mod;
        s.blocked_starts = blocked;
        s.steering_device[0] = joystick(1);
        s.steering_device[1] = joystick(38);
        void *player = engine::player();
        void *car = player ? engine::world.vehicle(player) : nullptr;
        if (car && engine::known(car, false) && engine::world.type(car) == MML_ACTOR_CAR) {
            const auto v = read<Span>(car, sites.seats);
            if (!v.valid(sites.stride, 128)) return;
            s.has_car = 1;
            const auto *seat = v.at(0, sites.stride);
            s.driver_present = seat && read<void *>(seat, 0x10);
            s.vehicle_enabled = read<unsigned char>(car, sites.enabled) != 0;
            s.direct_steering = read<unsigned char>(car, sites.analog) != 0;
        }
        ok = true;
    }) || !ok) return 0;
    *out = s;
    return 1;
}

int FfbDevice(int index, MmlFfbDevice *out) {
    if (!EngineFeedbackReady() || GetCurrentThreadId() != MainThread() || !out ||
        out->size < sizeof *out || index < 0) return 0;
    MmlFfbDevice d{sizeof d};
    DIDEVICEINSTANCEA info{sizeof info};
    bool ok = false;
    if (!engine::attempt([&] {
        const auto v = read<Span>(sites.joysticks, 0);
        if (!v.valid(sizeof(void *), 1024)) return;
        auto *element = v.at(static_cast<size_t>(index), sizeof(void *));
        auto *j = element ? read<void *>(element, 0) : nullptr;
        if (!j) return;
        auto *device = read<IDirectInputDevice7A *>(j, sites.device);
        if (!joy::DeviceCaps(device, &d) || FAILED(device->GetDeviceInfo(&info))) return;
        d.acquire_requested = read<unsigned char>(j, sites.acquired) != 0;
        ok = true;
    }) || !ok) return 0;
    info.tszProductName[MAX_PATH - 1] = 0;
    snprintf(d.guid, sizeof d.guid, "%s", joy::GuidText(info.guidInstance).c_str());
    snprintf(d.product, sizeof d.product, "%s", AcpToUtf8(info.tszProductName).c_str());
    *out = d;
    return 1;
}
} // namespace host
