#include <mml/mml.h>

#include "backends.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace {
enum Method { Off, Fsr, Dlss };
const MmlHost *host;
MmlMod *owner;
Method active = Off;
unsigned quality = 2;
bool fsrLoaded, dlssLoaded;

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

void ApplySettings() {
    const auto requested = static_cast<Method>(ReadChoice("method", LegacyMethod(), Off, Dlss));
    quality = ReadChoice("quality", ReadChoice("upscale", 2, 0, 5), 0, 5);
    Method next = requested;
    if ((next == Fsr && !fsrLoaded) || (next == Dlss && !dlssLoaded)) next = Off;
    if (active != next) {
        // Every graphics service identifies both providers by the same mod handle.
        // Release the old requests before the newly selected provider can set any.
        if (active == Fsr) antialiasing::ConfigureFsr(0);
        if (active == Dlss) antialiasing::ConfigureDlss(false, quality);
        active = next;
    }
    if (active == Fsr) antialiasing::ConfigureFsr(std::max(quality, 1u));
    if (active == Dlss) antialiasing::ConfigureDlss(true, quality);
}

void OnConfig(const MmlEvent *, void *) { ApplySettings(); }

void Switch(void *) {
    const char *next = active == Fsr ? "2" : "1";
    host->config_set(owner, "method", next);
}

int Status(const char *, MmlReply *reply, void *) {
    constexpr const char *names[] = {"off", "fsr", "dlss"};
    char json[128];
    std::snprintf(json, sizeof json, R"({"method":"%s","quality":%u})", names[active], quality);
    host->reply_append(reply, json, size_t(-1));
    return 0;
}
}

MML_EXPORT uint32_t mml_mod_api(void) { return MML_API_VERSION; }

MML_EXPORT int mml_mod_load(const MmlHost *api, MmlMod *mod) {
    host = api;
    owner = mod;
    fsrLoaded = antialiasing::LoadFsr(api, mod) == 0;
    dlssLoaded = antialiasing::LoadDlss(api, mod) == 0;
    if (!fsrLoaded && !dlssLoaded) return 1;
    ImportLegacySettings();
    host->subscribe(mod, MML_EVENT_CONFIG_CHANGED, OnConfig, nullptr);
    host->command(mod, "state", "{} -> selected method and quality", Status, nullptr);
    const char *legacyKey = host->config_string(mod, "hotkey", "F12");
    host->hotkey(mod, host->config_string(mod, "switch_key", legacyKey), Switch, nullptr);
    ApplySettings();
    return 0;
}

MML_EXPORT void mml_mod_unload(MmlMod *) {
    if (dlssLoaded) antialiasing::UnloadDlss();
    if (fsrLoaded) antialiasing::UnloadFsr();
}
