// Optional frame pump for a D3D8 runtime compiled with MML. The factory
// outlives its devices. This never calls mod code while the device lock is held.
#pragma once

#include "mml/engine_render.h"
#include <atomic>
#include <chrono>
#include <windows.h>

#ifdef _WIN64
extern "C" __declspec(dllimport) void __cdecl MmlHf1Factory();
extern "C" __declspec(dllimport) int __cdecl MmlHf1Paced() noexcept;
#endif

namespace mml_port {
class PresentSession final {
    using Clock = std::chrono::steady_clock;
    std::atomic<DWORD> owner{0};
    std::atomic<const void *> primary{nullptr};
    bool running = false;
    bool inside = false;
    Clock::time_point last{};

public:
#ifdef _WIN64
    // Constructed before the private D3D9 factory, outside loader lock.
    PresentSession() noexcept { MmlHf1Factory(); }
#endif
    ~PresentSession() { stop(); }

    // Use the first device with a successful present. A lost or resetting
    // device does not emit a frame. A replacement starts its own time base.
    bool presented(void *source, HRESULT result, void *device9 = nullptr) noexcept {
        if (!source || FAILED(result)) return false;
        DWORD thread = GetCurrentThreadId();
        DWORD vacant = 0;
        if (!owner.compare_exchange_strong(vacant, thread) && vacant != thread) return false;
        if (inside) return false;
        inside = true;
        if (!vacant)
            running = mml_engine_start(MML_ENGINE_ABI, MML_ENGINE_PRESENT | (device9 ? MML_ENGINE_DEVICE : 0)) != 0;
        const void *device = nullptr;
        bool sent = false;
        if (running && (primary.compare_exchange_strong(device, source) || device == source)) {
            if (!device && device9) mml_engine_device(MML_DEVICE_ATTACH, source, device9, 1);
            auto now = Clock::now();
            double dt = device ? std::chrono::duration<double>(now - last).count() : 0.0;
            last = now;
            sent = mml_engine_frame(dt) != 0;
        }
        inside = false;
        return sent;
    }

    template<class Present>
    HRESULT show(void *source, Present native) noexcept {
        if (owner.load() != GetCurrentThreadId() || inside || !running || primary.load() != source) return native();
        inside = true;
        const HRESULT result = mml_engine_present(source, [](void *ctx) -> long {
            return (*static_cast<Present *>(ctx))();
        }, &native);
        inside = false;
        return result;
    }

    void notify(unsigned action, void *source, void *device9, bool success = true) noexcept {
        if (owner.load() != GetCurrentThreadId() || inside || !running || primary.load() != source) return;
        inside = true;
        mml_engine_device(action, source, device9, success);
        inside = false;
    }

    void released(void *source) noexcept {
        notify(MML_DEVICE_DETACH, source, nullptr);
        const void *expected = source;
        primary.compare_exchange_strong(expected, nullptr);
    }

    bool stop() noexcept {
        if (owner.load() != GetCurrentThreadId() || !running || inside) return false;
        inside = true;
        running = false;
        bool stopped = mml_engine_stop() != 0;
        inside = false;
        return stopped;
    }
};
} // namespace mml_port
