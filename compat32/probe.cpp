// Deliberately built Win32 only. Exercise a nested SDK callback and process
// loss without touching the actual game or using addresses in it.
#include <windows.h>
#include "mml/mml.h"
#include <cstdio>
#include <cstring>
#include <thread>

static_assert(sizeof(void *) == 4);
namespace {
const MmlHost *api;
MmlMod *owner;
int posts, nested;
DWORD thread;
void event(const MmlEvent *ev, void *user) {
    if (user == &nested && ev->size == sizeof *ev && ev->hit &&
        ev->hit->attacker == api->human_player(owner) && ev->hit->part == 2 &&
        ev->actor != ev->hit->attacker && ev->hit->pos.z == 3 && GetCurrentThreadId() == thread)
        ++nested;
}
int check(const char *, MmlReply *r, void *user) {
    void *people[4]{};
    int count = api->humans_list(owner, people, 4);
    void *player = api->human_player(owner);
    MmlActorState actor{};
    actor.size = 1;
    if (api->actor_state(owner, player, &actor) || actor.size != 1) return 7;
    int calls = 0;
    auto run = [](void *p) { ++*static_cast<int *>(p); };
    uint64_t job = api->scene_owned_submit(owner, run, &calls);
    if (!job || api->scene_owned_submit(owner, run, &calls) ||
        api->scene_owned_join(owner, job + 1, 0) || !api->scene_owned_join(owner, job, 0) ||
        api->scene_owned_join(owner, job, 0) || calls != 1) return 8;
    auto cancel = api->scene_owned_submit(owner, run, &calls);
    if (!cancel || job == cancel || api->scene_owned_join(owner, cancel, 1) ||
        api->scene_owned_join(owner, cancel, 0) || calls < 1 || calls > 2) return 9;
    actor.size = sizeof actor;
    MmlVec3 xyz{};
    float matrix[16]{};
    if (user != &posts || count != 3 || !player || people[0] != player ||
        !api->actor_state(owner, player, &actor) || actor.size != sizeof actor ||
        !actor.frame || actor.frame != api->actor_frame(owner, player) ||
        !api->frame_world(owner, actor.frame, matrix) ||
        !api->actor_world_position(owner, player, &xyz) ||
        api->actor_frame(owner, reinterpret_cast<void *>(1))) {
        api->reply_error(r, "object conversion");
        return 1;
    }
    // The size can be followed by a comma in the public C declaration.
    // Never let an output byte escape a historical prefix.
    if (MML_HAS(api, frame_info)) {
        MmlFrameInfo small{sizeof(uint32_t), 0xdeadbeef};
        if (api->frame_info(owner, actor.frame, &small) || small.size != 4 || small.type != 0xdeadbeef)
            return 10;
    }
    const char *one = api->config_string(owner, "absent", "first");
    const char *two = api->config_string(owner, "absent", "second");
    if (strcmp(one, "first") || strcmp(two, "second")) return 2;
    MmlHumanHit hit{};
    hit.type = 42;
    hit.attacker = player;
    hit.dir = {4, 5, 6};
    hit.pos = {1, 2, 3};
    hit.part = 2;
    hit.damage = 1;
    if (!api->human_hit(owner, people[2], &hit)) return 3;
    uint8_t bytes[] = {7, 0, 9}, copy[] = {1, 1, 1, 1};
    if (!api->state_put(owner, "binary", bytes, sizeof bytes) ||
        api->state_get(owner, "binary", nullptr, 0) != sizeof bytes ||
        api->state_get(owner, "binary", copy, 2) != sizeof bytes || copy[0] != 7 || copy[1] || copy[2] != 1) return 4;
    char data[256];
    snprintf(data, sizeof data, "[%d,%d,%.1f,%.1f,%u,%zu]", posts, nested, xyz.x, matrix[12],
             static_cast<unsigned>(GetCurrentProcessId()), sizeof(void *));
    api->reply_append(r, data, size_t(-1));
    return 0;
}
MmlChannel *response;
int answer(const char *, MmlReply *r, void *) {
    bool verified = false;
    std::thread([&] {
        uint64_t value = 0, version = 0;
        verified = api->channel_wait(response, 0, 1000) &&
            api->channel_read(response, &value, sizeof value, &version) == sizeof value &&
            version && value == ~0x1234567887654321ull;
    }).join();
    if (!verified) return 1;
    api->reply_append(r, "true", 4);
    return 0;
}
int exitNow(const char *, MmlReply *, void *) {
    ExitProcess(74);
}
} // namespace
MML_EXPORT uint32_t mml_mod_api() { return MML_API_VERSION; }
MML_EXPORT int mml_mod_load(const MmlHost *h, MmlMod *m) {
    api = h;
    owner = m;
    thread = GetCurrentThreadId();
    if (MML_HAS(h, mem_read) || MML_HAS(h, hook) || MML_HAS(h, render_device) ||
        !MML_HAS(h, post) || !MML_HAS(h, human_hit) || !MML_HAS(h, scene_owned_submit) ||
        !MML_HAS(h, scene_owned_join)) return 5;
    std::thread([=] {
        h->post(m, [](void *p) {
            if (p == &posts && thread == GetCurrentThreadId()) ++posts;
        }, &posts);
    }).join();
    if (!h->subscribe(m, MML_EVENT_HUMAN_HIT, event, &nested) ||
        !h->command(m, "check", "ABI round trip", check, &posts) ||
        !h->command(m, "exit", "worker lost", exitNow, nullptr)) return 6;
    if (!strcmp(h->mod_id(m), "refused")) {
        h->log(m, MML_LOG_ERROR, "unsupported game %s", h->game_build());
        h->log(m, MML_LOG_INFO, "shutdown");
        return 7;
    }
    if (!strcmp(h->mod_id(m), "legacy_pair")) {
        uint64_t v = 0x1234567887654321ull;
        auto request = h->channel_open(m, "request", sizeof v);
        response = h->channel_open(m, "reply", sizeof v);
        if (!request || !response || h->channel_open(m, "request", sizeof v + 1) ||
            !h->channel_write(request, &v, sizeof v) || !h->command(m, "answer", "", answer, nullptr)) return 8;
    }
    return 0;
}
MML_EXPORT void mml_mod_unload(MmlMod *) {}
