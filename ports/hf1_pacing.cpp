// Hf1 frame clock. The game owns every input, update, render and Present.
#include "hf1_pacing.h"
#include "hf1_clock.h"
#include "hf1_time.h"
#include "../host/pacing.h"
#include <windows.h>
#include <chrono>
#include <cwchar>

namespace hf1::pacing {
namespace {
using host::pacing::service;
thread_local unsigned submitting;
Rates rates{};
HANDLE timer;
bool attemptedTimer;
constexpr unsigned maxSamples = 64;
unsigned samples[maxSamples]{}, sampleCount;
struct Run {
    Clock clock{};
    unsigned loop, generation;
    unsigned gameMs, gameNs, previousNs, sample;
    float fraction;
    bool enabled, race, text, pending;
} run{};

uint64_t now() {
    using namespace std::chrono;
    return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
}
void waitFor(uint64_t deadline) {
    // Use absolute deadlines, recheck after waking. Avoid changing the
    // system's timer resolution or spinning for a complete frame.
    for (;;) {
        const auto t = now();
        if (t >= deadline || deadline - t > 52000000) break;
        const auto left = deadline - t;
        if (left > 350000) {
            if (!attemptedTimer) {
                attemptedTimer = true;
                timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                                TIMER_MODIFY_STATE | SYNCHRONIZE);
            }
            LARGE_INTEGER due;
            due.QuadPart = -static_cast<LONGLONG>((left - 200000) / 100);
            if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
                WaitForSingleObject(timer, 52);
                continue;
            }
            if (left > 1500000) { Sleep(1); continue; }
        }
        YieldProcessor();
    }
}

bool same(unsigned loop) {
    const auto &s = service.sample;
    return run.enabled && loop == run.loop && s.generation == run.generation && (s.policy.loops & loop);
}

unsigned measure(unsigned loop, void *graph, unsigned minimum, unsigned limit, Timer native,
                 bool safe, bool race, bool credits) {
    auto &s = service.sample;
    const bool enable = safe && (s.policy.loops & loop);
    const bool resume = enable && run.race == race && run.text == credits && same(loop);
    // Keep IGraph synchronized for uncapped menus, device resets and an
    // immediate switch back to native timing. Preserve the very first
    // positive interval of a cutscene, even if the load consumed no time.
    unsigned ms = native(graph, enable ? 0u : minimum, limit);
    const auto t = now();
    if (!resume) {
        run = {};
        run.loop = loop;
        run.generation = s.generation;
        run.enabled = enable;
        run.race = race;
        run.text = credits;
        if (enable && !ms) ms = 1;
        mml_clock_start(&run.clock, t, enable ? s.policy.max_fps : 0u, ms);
    } else {
        run.previousNs = run.gameNs;
        unsigned fixture = 0;
        if (sampleCount && loop == MML_PACE_GAME) {
            fixture = samples[run.sample];
            if (++run.sample == sampleCount) run.sample = 0;
        }
        mml_clock_step(&run.clock, t, limit, fixture);
    }
    run.pending = true;
    run.gameMs = run.clock.whole;
    run.gameNs = run.clock.elapsed;
    run.fraction = run.clock.carry * 1.e-6f;
    s.active = enable;
    s.loop = loop;
    s.step_ms = run.clock.whole;
    s.duration_ns = run.clock.elapsed;
    s.frame_ms = run.clock.elapsed * 1.e-6f;
    s.carry_ms = run.clock.carry * 1.e-6f;
    s.elapsed_ms += s.step_ms;
    if (s.duration_ns < 1000000) ++s.sub_ms_frames;
    ++s.steps;
    return s.step_ms;
}
} // namespace

void reset() {
    run = {};
    motion::resetWeather();
}
void start(const PacingSites &sites) {
    reset();
    rates = {};
    sampleCount = 0;
    // Deterministic engine tests can feed exact frame durations to the
    // native loop. This does not select a cap or synthesize input.
    wchar_t text[6 * maxSamples + 1]{};
    if (GetEnvironmentVariableW(L"MML_HF1_STATE", nullptr, 0) &&
        GetEnvironmentVariableW(L"MML_HF1_STEP_US", text, _countof(text)) < _countof(text) && *text) {
        // A single number or a cycle of positive microsecond intervals.
        // A malformed list leaves the live monotonic clock in charge.
        const wchar_t *p = text;
        for (unsigned i = 0; i != maxSamples; ++i) {
            if (*p < L'1' || *p > L'9') break;
            wchar_t *end = nullptr;
            auto us = std::wcstoul(p, &end, 10);
            if (us < 100 || us > 83000 || (*end && *end != L',')) break;
            samples[i] = us * 1000;
            if (!*end) { sampleCount = i + 1; break; }
            p = end + 1;
        }
    }
    service.start(sites.complete() ? (MML_PACE_GAME | MML_PACE_MENU) : 0);
}
void stop() {
    reset();
    service = {};
    if (timer) CloseHandle(timer);
    timer = nullptr;
    attemptedTimer = false;
}

unsigned credits(void *graph, Timer native) {
    return measure(MML_PACE_MENU, graph, 1, 200, native, true, false, true);
}
unsigned step(unsigned loop, void *graph, unsigned limit, Timer native, bool safe, bool race) {
    return measure(loop, graph, race ? 1u : 16u, limit, native, safe, race, false);
}

unsigned duration(unsigned loop, unsigned ms) {
    return run.pending && same(loop) && ms == run.gameMs ? run.gameNs : 0;
}
unsigned previousDuration() { return run.previousNs; }
unsigned worldDuration() { return run.pending && same(MML_PACE_GAME) ? run.gameNs : 0; }
float fraction() { return run.fraction; }
float sourceFraction() { return run.clock.carry * 1.e-6f; }
bool scale(unsigned before, Tape &tape) {
    if (!duration(MML_PACE_GAME, before)) return false;
    run.gameNs = mml_scaled_interval(&run.clock, &tape);
    run.gameMs = tape.step;
    if (!run.gameNs) return false;
    run.fraction = tape.fraction * 1.e-6f;
    return true;
}
double seconds(unsigned ms) {
    // A native replay may override the live interval after cutscene scaling.
    const unsigned ns = duration(run.loop, ms);
    return ns ? static_cast<double>(ns) * 1.e-9 : ms * .001;
}

bool present(unsigned loop, void *graph, Display native) {
    if (!loop) return false;
    auto &s = service.sample;
    const bool paced = run.pending && same(loop);
    if (paced && run.clock.period) waitFor(run.clock.deadline);
    run.pending = false;
    ++s.frames;
    mml_clock_display(&rates, now(), s.frames, s.steps);
    s.fps = rates.fps;
    s.steps_per_second = rates.ticks;
    struct Submission {
        unsigned previous = submitting;
        explicit Submission(unsigned kind) { submitting = kind; }
        ~Submission() { submitting = previous; }
    } submission(loop);
    native(graph);
    return true;
}

// The private D3D8 frontend checks the live policy on the Present stack.
// No game access from the device worker or from unowned Present calls.
extern "C" __declspec(dllexport) int __cdecl MmlHf1Paced() noexcept {
    return submitting && (service.sample.policy.loops & submitting);
}
} // namespace hf1::pacing
