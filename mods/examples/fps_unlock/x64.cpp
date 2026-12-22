// The engine adapter owns the clock and native time conversions.
#include "mml/mml.h"
#include <algorithm>
#include <cstdio>

namespace {
const MmlHost *api;
MmlMod *self;
bool enabled, show;
MmlPacingPolicy request{};
uint32_t tried;

bool sample(MmlPacingState &s) {
    s.size = sizeof s;
    return api->pacing_state(self, &s) != 0;
}
void toggle(void *) { api->config_set(self, "enabled", enabled ? "false" : "true"); }
void counter(void *) { api->config_set(self, "show", show ? "false" : "true"); }

void apply() {
    const bool ok = api->pacing_policy(self, enabled ? &request : nullptr) != 0;
    MmlPacingState s{};
    if (sample(s)) tried = s.generation;
    if (!ok) api->log(self, MML_LOG_INFO, "Waiting for the display clock to become available.");
}
void settings(const MmlEvent *, void *) {
    enabled = api->config_number(self, "enabled", 1) != 0;
    show = api->config_number(self, "show", 0) != 0;
    const auto cap = api->config_number(self, "max_fps", 0);
    uint32_t loops = MML_PACE_GAME;
    if (api->config_number(self, "menu", 1)) loops |= MML_PACE_MENU;
    request = {sizeof request, loops, cap > 0 ? static_cast<uint32_t>(std::clamp(cap, 20., 10000.)) : 0u, 0};
    api->hotkey(self, api->config_string(self, "hotkey", "F11"), toggle, nullptr);
    api->hotkey(self, api->config_string(self, "show_hotkey", "Shift+F11"), counter, nullptr);
    apply();
}
void frame(const MmlEvent *, void *) {
    MmlPacingState s{};
    if ((!enabled && !show) || !sample(s)) return;
    if (enabled && !s.owned && !s.policy.loops && s.generation != tried) apply();
    if (!show || !MML_HAS(api, draw_text) || !MML_HAS(api, draw_rect) || !MML_HAS(api, draw_text_width)) return;
    char line[128];
    std::snprintf(line, sizeof line, "%.1f FPS   %.1f Hz   %.3f ms%s", s.fps, s.steps_per_second, s.frame_ms,
                  s.loop == MML_PACE_MENU ? "   menu" : "");
    api->draw_rect(self, 4, 4, api->draw_text_width(MML_FONT_SMALL, 12, line) + 10, 16, 0x90000000u, 1);
    api->draw_text(self, 9, 5, 12, 0xFFFFE070u, MML_FONT_SMALL, MML_DRAW_LEFT, line);
}
int status(const char *, MmlReply *reply, void *) {
    MmlPacingState s{};
    if (!sample(s)) return 1;
    char out[900];
    std::snprintf(out, sizeof out,
        "{\"enabled\":%s,\"owned\":%s,\"show\":%s,\"loops\":%u,\"max_fps\":%u,\"generation\":%u,"
        "\"loop\":%u,\"active\":%u,\"step_ms\":%u,\"frame_ms\":%.6f,\"duration_ns\":%u,\"carry_ms\":%.6f,"
        "\"fps\":%.3f,\"steps_per_second\":%.3f,\"frames\":%llu,\"sub_ms_frames\":%llu,"
        "\"steps\":%llu,\"elapsed_ms\":%llu,\"actor_steps\":%llu,\"small_rotations\":%llu}",
        enabled ? "true" : "false", s.owned ? "true" : "false", show ? "true" : "false",
        s.policy.loops, s.policy.max_fps, s.generation, s.loop, s.active, s.step_ms, s.frame_ms, s.duration_ns,
        s.carry_ms, s.fps, s.steps_per_second, s.frames, s.sub_ms_frames, s.steps, s.elapsed_ms,
        s.actor_steps, s.small_rotations);
    api->reply_append(reply, out, static_cast<size_t>(-1));
    return 0;
}
} // namespace

MML_EXPORT uint32_t mml_mod_api() { return MML_API_VERSION; }
MML_EXPORT int mml_mod_load(const MmlHost *host, MmlMod *mod) {
    if (!MML_HAS(host, pacing_policy) || !MML_HAS(host, pacing_state) ||
        !MML_HAS(host, config_set) || !MML_HAS(host, hotkey)) return 1;
    api = host;
    self = mod;
    settings(nullptr, nullptr);
    api->subscribe(self, MML_EVENT_CONFIG_CHANGED, settings, nullptr);
    api->subscribe(self, MML_EVENT_FRAME, frame, nullptr);
    api->command(self, "status", "Display cadence, game clock, owner and pose counters", status, nullptr);
    return 0;
}
MML_EXPORT void mml_mod_unload(MmlMod *) { api->pacing_policy(self, nullptr); }
