#include <mml/mml.h>

#include "backends.h"
#include "../fsr/frames.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>

namespace {
using namespace antialiasing;
using Clock = std::chrono::steady_clock;
constexpr const char *binaryVersion = "0.3.3";
constexpr const char *names[] = {"off", "fsr", "dlss"};
const MmlHost *host;
MmlMod *owner;
Method active = Off;
unsigned quality = 2, fsrVersion;
Method requested = Off, trial = Off;
Capabilities caps;
Reason reason = Reason::None;
int probe;
Clock::time_point started;
bool switchWarning;

unsigned ReadChoice(const char *key, unsigned fallback, unsigned min, unsigned max) {
    const double value = host->config_number(owner, key, fallback);
    if (!std::isfinite(value)) return fallback;
    return static_cast<unsigned>(std::lround(std::clamp(value, double(min), double(max))));
}

Method LegacyMethod() {
    if (!host->config_json(owner, "on") && !host->config_json(owner, "upscale")) return Fsr;
    return ReadChoice("on", 1, 0, 1) ? Dlss : Off;
}

void ImportLegacySettings() {
    if (!host->config_json(owner, "method")) {
        switch (LegacyMethod()) {
        case Dlss: host->config_set(owner, "method", "2"); break;
        case Off: host->config_set(owner, "method", "0"); break;
        case Fsr: break;
        }
    }
    if (!host->config_json(owner, "quality") && host->config_json(owner, "upscale")) {
        const unsigned legacyQuality = ReadChoice("upscale", 2, 0, 5);
        const char value[] = {static_cast<char>('0' + legacyQuality), '\0'};
        host->config_set(owner, "quality", value);
    }
}

// Read the actual adapter from one SDK pass. A system can have more
// than one GPU. Do not select by the desktop adapter or a name string.
void Identify(const MmlGfxFrame *frame, void *) {
    caps.identified = true;
    if (MML_GFX_HAS(frame, adapter_device)) {
        caps.vendor = frame->adapter_vendor;
        caps.device = frame->adapter_device;
    }
}

void RemoveProbe() {
    if (probe > 0) host->gfx_pass_remove(owner, probe);
    probe = 0;
}

void Apply(bool settings = false) {
    const auto wanted = trial != Off ? trial : requested;
    if (settings)
        host->log(owner, MML_LOG_INFO, "Upscaler preferences method=%s quality=%u fsr_version=%u frame_gen=%u fg_stand_in=%u",
                  names[requested], quality, fsrVersion, ReadChoice("frame_gen", 0, 0, 3), ReadChoice("fg_stand_in", 0, 0, 1));
    if (wanted == Off) RemoveProbe();
    else if (!caps.identified && !probe) {
        probe = host->gfx_pass(owner, 10, Identify, nullptr);
        if (probe <= 0) {
            probe = 0;
            caps.identified = true;
            caps.dlssStatus = Availability::Failed;
        }
    }
    const auto next = caps.choose(wanted);
    const bool change = active != next.method;
    if (change) {
        // Both providers share a mod handle. Retire the previous requests
        // before allowing another provider to own any graphics service.
        if (active == Fsr) ConfigureFsr(0);
        if (active == Dlss) ConfigureDlss(false, quality);
        active = next.method;
        if (active == Dlss) caps.dlssStatus = Availability::Unknown;
        if (active == Fsr) caps.fsrStatus = Availability::Unknown;
        started = Clock::now();
        switchWarning = false;
    }
    if (change || settings) {
        if (active == Fsr) ConfigureFsr(std::max(quality, 1u));
        if (active == Dlss && !ConfigureDlss(true, quality)) {
            caps.dlssStatus = Availability::Failed;
            trial = Off;
            Apply();
            return;
        }
    }
    if (reason != next.reason || change) {
        reason = next.reason;
        if (reason != Reason::Detecting)
            host->log(owner, reason == Reason::None ? MML_LOG_INFO : MML_LOG_WARN,
                      "Upscaler requested=%s active=%s reason=%s adapter=%04x:%04x",
                      names[wanted], names[active], reasonName(reason), caps.vendor, caps.device);
    }
}

void ReadSettings() {
    const auto method = static_cast<Method>(ReadChoice("method", LegacyMethod(), Off, Dlss));
    auto mode = ReadChoice("quality", ReadChoice("upscale", 2, 0, 5), 0, 5);
    const auto version = fsr::versionChoice(host->config_number(owner, "fsr_version", 0));
    if (fsrVersion != version) {
        caps.fsrStatus = Availability::Unknown;
        fsrVersion = version;
        trial = Off;
    }
    if (method != requested || mode != quality) {
        caps.dlssStatus = caps.fsrStatus = Availability::Unknown;
        trial = Off;
    }
    requested = method;
    quality = mode;
    Apply(true);
}

void OnEvent(const MmlEvent *event, void *) {
    if (event->type == MML_EVENT_CONFIG_CHANGED) { ReadSettings(); return; }
    if (event->type == MML_EVENT_DEVICE_RESET_END) {
        if (event->value) {
            RemoveProbe();
            caps.identified = false;
            caps.vendor = caps.device = 0;
            caps.dlssStatus = caps.fsrStatus = Availability::Unknown;
            trial = Off;
            Apply(true);
        }
        return;
    }
    if (probe && caps.identified) {
        RemoveProbe();
        host->log(owner, MML_LOG_INFO, "Upscaler frame adapter=%04x:%04x", caps.vendor, caps.device);
        Apply();
    }
    if (active == Off) return;
    auto status = active == Dlss ? DlssStatus() : FsrStatus();
    // Another mod may own the upscaler for an entire mission. Its time
    // must not be charged to our backend startup timeout.
    if (status == Availability::Occupied) started = Clock::now();
    // A package can contain only the AMD half. Bound the wait for an
    // absent NGX worker without confusing an unsupported NR model with SR.
    if (active == Dlss && status == Availability::Unknown && Clock::now() - started > std::chrono::seconds(10))
        status = Availability::Failed;
    auto &known = active == Dlss ? caps.dlssStatus : caps.fsrStatus;
    known = status;
    if (status == Availability::Unsupported || status == Availability::Failed) {
        if (trial != Off)
            host->log(owner, MML_LOG_WARN, "Upscaler switch to %s failed. Saved preference unchanged.", names[trial]);
        trial = Off;
        Apply();
    } else if (trial != Off && active == trial && status == Availability::Ready) {
        // Persist an explicit hotkey choice only after the backend answers.
        trial = Off;
        host->config_set(owner, "method", active == Dlss ? "2" : "1");
    }
}

void Switch(void *) {
    if (trial != Off) {
        trial = Off;
        Apply();
        return;
    }
    const Method next = caps.toggle(active);
    if (next == active) {
        if (!switchWarning) host->log(owner, MML_LOG_INFO, "No other compatible upscaler. Keeping %s.", names[active]);
        switchWarning = true;
        return;
    }
    trial = next;
    Apply();
}

int Status(const char *, MmlReply *reply, void *) {
    const auto status = active == Dlss ? caps.dlssStatus : active == Fsr ? caps.fsrStatus : Availability::Unknown;
    char json[384];
    std::snprintf(json, sizeof json,
                  R"({"version":"%s","method":"%s","quality":%u,"requested":"%s","trial":"%s","reason":"%s","adapter_vendor":%u,"adapter_device":%u,"occupied":%s,"ready":%s})",
                  binaryVersion, names[active], quality, names[requested], names[trial], reasonName(reason), caps.vendor, caps.device,
                  status == Availability::Occupied ? "true" : "false", status == Availability::Ready ? "true" : "false");
    host->reply_append(reply, json, size_t(-1));
    return 0;
}
}

MML_EXPORT uint32_t mml_mod_api(void) { return MML_API_VERSION; }

MML_EXPORT int mml_mod_load(const MmlHost *api, MmlMod *mod) {
    host = api;
    owner = mod;
    caps.fsr = antialiasing::LoadFsr(api, mod) == 0;
    caps.dlss = antialiasing::LoadDlss(api, mod) == 0;
    if (!caps.fsr && !caps.dlss) return 1;
    host->log(owner, MML_LOG_INFO, "Upscaler binary %s", binaryVersion);
    ImportLegacySettings();
    for (auto event : {MML_EVENT_CONFIG_CHANGED, MML_EVENT_RENDER_END, MML_EVENT_DEVICE_RESET_END})
        host->subscribe(mod, event, OnEvent, nullptr);
    host->command(mod, "state", "{} -> requested and active methods, quality, adapter and fallback reason", Status, nullptr);
    const char *legacyKey = host->config_string(mod, "hotkey", "F12");
    host->hotkey(mod, host->config_string(mod, "switch_key", legacyKey), Switch, nullptr);
    ReadSettings();
    return 0;
}

MML_EXPORT void mml_mod_unload(MmlMod *) {
    RemoveProbe();
    if (caps.dlss) antialiasing::UnloadDlss();
    if (caps.fsr) antialiasing::UnloadFsr();
}
