#pragma once
#include <cstddef>
#include <cstdint>

namespace host {
struct FeedbackSites {
    void *start, *stop;
    const int *effects;
    void *manager;
    const uintptr_t *joysticks, *bindings;
    size_t active, id, seats, stride, enabled, analog, device, acquired;
};
bool EngineFeedbackBind(const FeedbackSites &sites);
bool EngineFeedbackReady();
} // namespace host
