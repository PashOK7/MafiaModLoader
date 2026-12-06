#include "mml/mml.h"
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace {
const MmlHost *g_host;
MmlMod *g_mod;

float Amount(const char *key, float fallback, double maximum) {
    const double value = g_host->config_number(g_mod, key, fallback);
    return std::isfinite(value) ? static_cast<float>(std::clamp(value, 0.0, maximum)) : fallback;
}

bool Configure() {
    if (!g_host->config_number(g_mod, "on", 1)) return g_host->scope_lens_set(g_mod, nullptr) != 0;
    const MmlScopeLensSettings settings{
        sizeof settings,
        Amount("distortion", 0.04f, 0.25), Amount("rim", 0.10f, 0.16), Amount("rim_blur", 0.80f, 1),
        Amount("reflections", 0.42f, 0.8), Amount("vignette", 0.12f, 0.35), Amount("glass_wear", 0.45f, 1),
        Amount("eye_shadow", 0.70f, 1), Amount("bevel", 0.65f, 1), Amount("ghost", 0.40f, 1),
        Amount("fringe", 0.60f, 1)
    };
    return g_host->scope_lens_set(g_mod, &settings) != 0;
}

void ConfigChanged(const MmlEvent *, void *) { Configure(); }

int Status(const char *, MmlReply *reply, void *) {
    MmlScopeLensState s{sizeof s};
    const bool enabled = g_host->scope_lens_state(g_mod, &s) != 0;
    char json[640];
    snprintf(json, sizeof json,
             "{\"enabled\":%s,\"scoped\":%s,\"draws\":%u,\"baked_skipped\":%u,\"reflection_draws\":%u,"
             "\"reticle_draws\":%u,\"rim_blur_draws\":%u,\"glass_draws\":%u,\"eye_shadow_draws\":%u,"
             "\"bevel_draws\":%u,\"ghost_draws\":%u,\"fringe_draws\":%u,\"entry_draws\":%u,\"seating\":%.4f,"
             "\"eye_offset\":[%.4f,%.4f],\"tube_offset\":[%.4f,%.4f],\"sight_offset_px\":[%.4f,%.4f],"
             "\"size\":[%u,%u],\"radius\":%.2f,\"sample_x\":%.5f,\"stage\":\"%s\",\"hr\":\"0x%08X\"}",
             enabled ? "true" : "false", s.scoped ? "true" : "false", s.draws, s.baked_skipped, s.reflection_draws,
             s.reticle_draws, s.rim_blur_draws, s.glass_draws, s.eye_shadow_draws, s.bevel_draws, s.ghost_draws,
             s.fringe_draws, s.entry_draws, s.seating, s.eye_offset[0], s.eye_offset[1], s.tube_offset[0],
             s.tube_offset[1], s.sight_offset_px[0], s.sight_offset_px[1], s.width, s.height, s.radius,
             enabled ? s.sample_x : 1.0f, enabled ? s.stage : "idle", s.result);
    g_host->reply_append(reply, json, size_t(-1));
    return 0;
}
} // namespace

MML_EXPORT int mml_mod_load(const MmlHost *host, MmlMod *mod) {
    if (!MML_HAS(host, scope_lens_state) || !host->scope_lens_set || !host->scope_lens_state) {
        host->log(mod, MML_LOG_ERROR, "Sniper Lens requires the native scope lens SDK");
        return 1;
    }
    g_host = host;
    g_mod = mod;
    if (!Configure()) return 2;
    host->subscribe(mod, MML_EVENT_CONFIG_CHANGED, ConfigChanged, nullptr);
    host->command(mod, "status", "scope state and successful lens draws", Status, nullptr);
    return 0;
}
