/* LoadRemover on Mafia-RE x64. The host owns the loading screen and
 * snapshots choices at the start of each transition. No per-frame work. */
#include "mml/mml.h"
#include <stdio.h>

static const MmlHost *api;
static MmlMod *owner;

static int sample(MmlLoadingState *s) {
    s->size = sizeof *s;
    return api->loading_state(owner, s);
}

static int apply_settings(void) {
    MmlLoadingPolicy p = {0};
    MmlLoadingState s = {0};
    p.size = sizeof p;
    p.mask = MML_LOAD_HIDE_PROGRESS;
    if (!api->config_number(owner, "hide_progress", 1))
        p.disabled |= MML_LOAD_HIDE_PROGRESS;
    /* Leave first-frame policy available to other mods unless requested. */
    if (api->config_number(owner, "delay_first_frame", 0)) {
        p.mask |= MML_LOAD_PRESENT;
        p.disabled |= MML_LOAD_PRESENT;
    }
    if (!sample(&s) || (p.mask & ~s.supported)) {
        api->log(owner, MML_LOG_ERROR, "This host does not support the requested loading options.");
        return 0;
    }
    if (!api->loading_policy(owner, &p)) {
        api->log(owner, MML_LOG_ERROR, "Loading options are busy. Previous policy retained.");
        return 0;
    }
    return 1;
}

static void changed(const MmlEvent *event, void *user) {
    (void)event;
    (void)user;
    apply_settings();
}

static int status(const char *args, MmlReply *reply, void *user) {
    MmlLoadingState s = {0};
    char out[512];
    int length;
    (void)args;
    (void)user;
    if (!sample(&s)) return 1;
    length = snprintf(out, sizeof out,
        "{\"owned\":%u,\"claimed\":%u,\"hide_progress\":%s,\"active_disabled\":%u,"
        "\"early_frame\":%s,\"ram_ready\":%s,\"ram_bytes\":%llu,"
        "\"first_ms\":%.3f,\"control_ms\":%.3f,\"controlled_frame_ms\":%.3f}",
        s.owned, s.claimed, (s.policy.disabled & MML_LOAD_HIDE_PROGRESS) ? "false" : "true",
        s.active_disabled, ((s.supported & ~s.policy.disabled) & MML_LOAD_PRESENT) ? "true" : "false",
        s.ram_ready ? "true" : "false", (unsigned long long)s.ram_bytes,
        s.first_ms, s.control_ms, s.controlled_frame_ms);
    if (length < 0 || (size_t)length >= sizeof out) return 1;
    api->reply_append(reply, out, (size_t)length);
    return 0;
}

MML_EXPORT uint32_t mml_mod_api(void) { return MML_API_VERSION; }
MML_EXPORT int mml_mod_load(const MmlHost *host, MmlMod *mod) {
    if (!MML_HAS(host, loading_policy) || !MML_HAS(host, loading_state) ||
        !MML_HAS(host, config_number) || !MML_HAS(host, log) || !MML_HAS(host, subscribe) ||
        !MML_HAS(host, command) || !MML_HAS(host, reply_append)) return 1;
    api = host;
    owner = mod;
    if (!apply_settings()) return 1;
    if (!api->subscribe(owner, MML_EVENT_CONFIG_CHANGED, changed, NULL) ||
        !api->command(owner, "status", "Effective next load settings and last entry timings", status, NULL)) {
        api->loading_policy(owner, NULL);
        return 1;
    }
    return 0;
}

MML_EXPORT void mml_mod_unload(MmlMod *mod) { api->loading_policy(mod, NULL); }
