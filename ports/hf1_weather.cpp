#include "hf1_time.h"
#include "hf1_pacing.h"
#include "../host/pacing.h"
#include <windows.h>
#include <cstring>
#include <vector>

namespace hf1::motion {
namespace {
struct WeatherTrack {
    double exact[3], sine, cosine;
    unsigned phase, valid;
    float lower, lifetime;
};
struct WeatherInterval {
    double endMs;
    unsigned ns, snow;
    float wind[3], density;
};
static_assert(sizeof(WeatherTrack) == 56 && sizeof(WeatherInterval) == 32);
struct History {
    void *scene, *elements;
    uint64_t step;
    unsigned generation;
} history{};
std::vector<WeatherTrack> positions;

template <class T> T read(const void *p, size_t offset) {
    T value;
    std::memcpy(&value, static_cast<const unsigned char *>(p) + offset, sizeof value);
    return value;
}
} // namespace

extern "C" {
float mml_weather_move(void *, WeatherTrack *, unsigned, const WeatherInterval *);
void *Hf1WeatherTeb{}, *Hf1WeatherScene{};
float Hf1WeatherMs{}, Hf1RainAlpha{};
}

void resetWeather() {
    positions.clear();
    history = {};
}

void weather(const WeatherSites &sites, void *scene, bool hold, void (*next)(void *)) {
    const auto &s = host::pacing::service.sample;
    const unsigned ns = hold ? 0 : pacing::worldDuration();
    if (!(s.policy.loops & MML_PACE_GAME) || (!ns && !hold) || !scene || Hf1WeatherTeb)
        return next(scene);
    const auto flags = read<unsigned>(scene, 0x340);
    const int count = read<int>(scene, 0x374);
    const auto *sector = read<void *>(scene, 0x278);
    if (!(flags & 1) || count <= 0 || !sector || !(read<unsigned>(sector, 0x228) & 1))
        return next(scene);

    auto *elements = read<void *>(scene, 0x348);
    const int capacity = read<int>(scene, 0x350), used = read<int>(scene, 0x354);
    if (used < 0 || used > capacity || (used && !elements)) return next(scene);
    const bool match = history.scene == scene && history.elements == elements && history.generation == s.generation;
    unsigned dt = match && history.step == s.steps ? 0 : ns;
    float alpha = 0;
    if (dt) {
        // Only reference pre-existing native elements. The renderer can
        // change its array at any time, including in the call below.
        if (!match || history.step + 1 != s.steps) positions.clear();
        const auto n = static_cast<unsigned>(count < used ? count : used);
        try { positions.resize(n); }
        catch (...) { return next(scene); }
        WeatherInterval clock{};
        clock.endMs = static_cast<double>(*sites.tick) + pacing::fraction();
        clock.ns = dt;
        clock.snow = (flags & 0x40) != 0;
        clock.density = read<float>(scene, 0x360);
        std::memcpy(clock.wind, static_cast<const unsigned char *>(scene) + 0x37c, sizeof clock.wind);
        alpha = mml_weather_move(elements, positions.data(), n, &clock);
        history = {scene, elements, s.steps, s.generation};
    }

    struct Scope {
        ~Scope() { Hf1WeatherTeb = Hf1WeatherScene = nullptr; }
    } scope;
    Hf1WeatherMs = dt * 1.e-6f;
    Hf1RainAlpha = alpha;
    Hf1WeatherScene = scene;
    Hf1WeatherTeb = NtCurrentTeb();
    next(scene);
}
} // namespace hf1::motion
