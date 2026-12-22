/* Offline test mod. Never put it in a game or a distribution. */
#include "mml/mml.h"
#include <windows.h>
#include <stdio.h>
#include <string.h>

static const MmlHost *H;
static unsigned posted, changes, ticks, missionSupported;
static unsigned configured;
static unsigned begin, world, end, reset, restored, failed, present, errors;
static unsigned shortcuts, bare, edges, holds, values, unavailable, violations;

static void shortcut(void *user) {
    if (user == &shortcuts) ++shortcuts;
    if (user == &bare) ++bare;
}
static void *previous;
static MmlMod *owner;
static DWORD thread;
static int service = 0x713;

static void on_event(const MmlEvent *e, void *user) {
    (void)user;
    if (e->type == MML_EVENT_FRAME && MML_HAS(H, hotkey)) {
        int f8 = H->key_code("F8");
        int slot = H->action_slot("Forwards");
        if (H->key_pressed(f8)) ++edges;
        if (H->key_down(f8)) ++holds;
        if (!H->key_down(0x11)) {
            ++unavailable;
            if (H->action_held(0) || H->key_down(f8)) ++violations;
        } else {
            if (slot != 0 || H->action_held(slot) != 0.75f || H->action_held(1) != 0.75f ||
                H->action_held(2) != 0.0f || H->action_slot("not-an-action") >= 0 ||
                H->action_held(-1) || H->action_pressed(60)) ++violations;
            if (H->action_pressed(slot) == 1.0f) ++values;
        }
        if (edges != shortcuts + bare) ++violations;
    }
    if (e->type == MML_EVENT_SERVICES_CHANGED) ++changes;
    if (e->type == MML_EVENT_MISSION_TICK) ++ticks;
    if (e->type == MML_EVENT_FRAME && MML_HAS(H, draw_text))
        H->draw_text(owner, 100, 50, 20, 0xff224466, 0, MML_DRAW_LEFT, "probe");
    if (e->type == MML_EVENT_MISSION_LOADED && MML_HAS(H, human_player) && !previous)
        previous = H->human_player(owner);
    if (e->type == MML_EVENT_CONFIG_CHANGED && e->name && !lstrcmpA(e->name, H->mod_id(owner))) ++configured;
}

static void on_post(void *user) {
    if (user == &service && GetCurrentThreadId() == thread) ++posted;
}

static int status(const char *args, MmlReply *reply, void *user) {
    unsigned version = 0;
    const int *p = (const int *)H->service_find("probe.test", 2, &version);
    char buf[390];
    (void)args;
    (void)user;
    snprintf(buf, sizeof buf, "{\"posted\":%u,\"changes\":%u,\"ticks\":%u,\"missions\":%u,"
             "\"version\":%u,\"self\":%d,\"thread\":%lu,\"configured\":%u,\"value\":%.1f,\"mission\":%d}",
             posted, changes, ticks, missionSupported, version, p == &service, thread,
             configured, H->config_number(owner, "sample.level", -1), H->mission_state());
    H->reply_append(reply, buf, (size_t)-1);
    return 0;
}

static MmlChannel *response;
static int answer(const char *args, MmlReply *reply, void *user) {
    uint64_t value = 0, version = 0;
    (void)args;
    (void)user;
    if (!H->channel_wait(response, 0, 1000) ||
        H->channel_read(response, &value, sizeof value, &version) != sizeof value ||
        !version || value != ~0x1234567887654321ull) return 1;
    H->reply_append(reply, "true", 4);
    return 0;
}

static int lensMode;
static int camera(MmlViewCamera *c, void *user) {
    (void)user;
    if (lensMode == 2) return 0;
    c->world[12] = -81;
    c->near_z = .5f;
    c->far_z = 100;
    c->tan_left = .5f;
    c->tan_right = 1.5f;
    return 1;
}
static int choose(const char *args, MmlReply *reply, void *user) {
    (void)user;
    if (strstr(args, "send")) {
        int ok = H->camera_action_send(owner, 1, -.5f, 1.f);
        H->reply_append(reply, ok ? "true" : "false", (size_t)-1);
        return 0;
    }
    lensMode = strstr(args, "remove") ? 0 : strstr(args, "decline") ? 2 : 1;
    if (!H->camera_provider(owner, 5, lensMode ? camera : NULL, NULL)) return 1;
    if (lensMode && !H->camera_action_capture(owner, 1, 1)) return 1;
    H->reply_append(reply, "true", 4);
    return 0;
}

static void graphics(const MmlEvent *e, void *user) {
    float point[3] = {10, 20, 40}, xy[3], origin[3], direction[3];
    MmlRenderCamera c = { sizeof c };
    (void)user;
    if (!e->device || e->device != H->render_device(8) || H->render_device(11)) ++errors;
    if (e->type == MML_EVENT_DEVICE_RESET_BEGIN || e->type == MML_EVENT_DEVICE_RESET_END) {
        if (e->type == MML_EVENT_DEVICE_RESET_BEGIN) ++reset;
        else if (e->value) ++restored;
        else ++failed;
        if (MML_HAS(H, camera_project) && H->camera_project(owner, point, xy)) ++errors;
        return;
    }
    if (e->type == MML_EVENT_PRESENT) {
        ++present;
        if (!MML_HAS(H, camera_project) && !H->render_device(9)) ++errors;
        return;
    }
    if (!e->scene || !e->world) ++errors;
    if (e->type != MML_EVENT_RENDER_WORLD && H->camera_projection_state(owner, NULL)) ++errors;
    if (e->type == MML_EVENT_RENDER_WORLD && lensMode == 1 &&
        (H->camera_projection_state(owner, NULL) != MML_CAMERA_PROJECTION_EXACT ||
         H->camera_projection_state(owner, e->scene))) ++errors;
    if (e->type == MML_EVENT_RENDER_BEGIN) ++begin;
    if (e->type == MML_EVENT_RENDER_END) ++end;
    if (e->type == MML_EVENT_RENDER_WORLD) {
        ++world;
        if (begin != world || end + 1 != world || !H->render_camera(&c) ||
            c.width != 1920 || c.height != 1080 || c.eye.x != 10 ||
            !H->camera_project(owner, point, xy) || xy[0] != 450 || xy[1] != 375 || xy[2] != 10 ||
            !H->camera_ray(owner, xy[0], xy[1], origin, direction) ||
            origin[2] != 30 || direction[0] || direction[1] || direction[2] != 1) ++errors;
        point[2] = 10;
        if (H->camera_project(owner, point, xy)) ++errors;
    }
}
static int graphics_status(const char *args, MmlReply *reply, void *user) {
    char buf[192];
    (void)args;
    (void)user;
    snprintf(buf, sizeof buf, "[%u,%u,%u,%u,%u,%u,%u,%u]", begin, world, end, reset, restored, failed, present, errors);
    H->reply_append(reply, buf, (size_t)-1);
    return 0;
}

static int inputs(const char *args, MmlReply *reply, void *user) {
    char buf[192];
    (void)args;
    (void)user;
    snprintf(buf, sizeof buf, "[%u,%u,%u,%u,%u,%u,%u]", shortcuts, bare, edges, holds, values, unavailable, violations);
    H->reply_append(reply, buf, (size_t)-1);
    return 0;
}

static int check_frames(void *player) {
    MmlBone bones[MML_BONE_COUNT] = {0};
    MmlFrameLocalPose pose = {sizeof pose};
    MmlFrameInfo info = {sizeof info};
    const MmlVec3 xyz = {4, 5, 6}, scale = {2, 2, 2};
    const float id[4] = {1, 0, 0, 0};
    const float zero[4] = {0, 0, 0, 0};
    void *model = H->actor_frame(owner, player);
    void *kids[3] = {0};
    float q[4] = {0};
    void *f;
    if (!MML_HAS(H, frame_pose_batch) || !MML_HAS(H, human_skeleton) ||
        H->human_skeleton(owner, player, bones, MML_BONE_COUNT) != MML_BONE_COUNT ||
        !bones[MML_BONE_ROOT].frame || !bones[MML_BONE_PELVIS].frame || bones[MML_BONE_R_THIGH].frame ||
        H->frame_children(owner, model, 0, NULL, 0) != 1 ||
        H->frame_children(owner, model, 1, kids, 2) != 6 || kids[0] != bones[MML_BONE_ROOT].frame ||
        kids[1] != bones[MML_BONE_PELVIS].frame || kids[2]) return 0;
    f = H->frame_find_child(owner, model, "neck");
    if (!f || f != bones[MML_BONE_NECK].frame || !H->frame_info(owner, f, &info) ||
        strcmp(info.name, "neck") || info.type != 5 || H->frame_is_on(owner, f) != 1 ||
        !H->frame_set_on(owner, f, 0) || H->frame_is_on(owner, f) != 0 ||
        !H->frame_set_on(owner, f, 1) || !H->frame_local_pose(owner, f, &pose) || pose.pos.y != 1.7f ||
        !H->frame_quat_from_matrix(owner, bones[MML_BONE_NECK].world, q) || q[0] != 1 ||
        H->frame_local_write(owner, f, NULL, zero) || H->frame_local_write(owner, previous, &xyz, id) ||
        H->bone_set(owner, previous, id, NULL)) return 0;
    {
        MmlVec3 original = pose.pos;
        MmlFramePoseWrite batch[2] = {{f, &xyz, id}, {previous, &xyz, id}};
        if (H->frame_pose_batch(owner, model, batch, 2) ||
            !H->frame_local_pose(owner, f, &pose) || pose.pos.x != 0) return 0;
        batch[1].frame = kids[1];
        batch[1].position = NULL;
        if (!H->frame_pose_batch(owner, model, batch, 2) || !H->frame_local_scale(owner, f, &scale) ||
            !H->frame_local_pose(owner, f, &pose) || pose.pos.x != 4 || pose.scale.y != 2 ||
            !H->frame_local_write(owner, f, &original, NULL) || !H->frame_refresh(owner, model, 1)) return 0;
    }
    return 1;
}

static int check_actor(void *player, int stale) {
    MmlActorState a = {sizeof a};
    MmlHumanMotionState s = {sizeof s};
    MmlVec3 p = {4, 2, 14}, local;
    void *actors[3] = {NULL, NULL, NULL};
    float origin[3] = {0, 0, 0};
    if (!MML_HAS(H, actors_list) || !MML_HAS(H, world_near) ||
        H->actors_list(owner, -1, NULL, 0) != 5 || H->actors_list(owner, 4, actors, 1) != 2 ||
        !actors[0] || actors[1] || H->actors_list(owner, 2, actors, 2) != 2 ||
        H->world_near(owner, origin, 30, 4, actors, 2) != 3 || actors[2] ||
        !H->actor_world_position(owner, actors[0], &p) || p.x != 3 ||
        !H->actor_world_position(owner, actors[1], &p) || p.x != -7) return 0;
    p.x = 4; p.y = 2; p.z = 14;
    if (!MML_HAS(H, human_motion_state) || !MML_HAS(H, frame_world_to_parent) ||
        !MML_HAS(H, actor_state) || !MML_HAS(H, human_clear_fall_speed)) return 0;
    if (!H->actor_state(owner, player, &a) || !a.alive || !a.class_token || a.kind != 2 ||
        a.local_position.x != 2 || a.facing.z != 1 || !H->frame_world_to_parent(owner, a.frame, &p, &local) ||
        local.x != 2 || local.y != 0 || local.z != 0 ||
        !H->actor_world_position(owner, player, &p) || p.x != 12.5f || p.y != -3 || p.z != 8) return 0;
    if (stale && (H->actor_state(owner, previous, &a) || H->human_motion_state(owner, previous, 0, &s) ||
                  H->human_clear_fall_speed(owner, previous))) return 0;
    if (!H->human_motion_state(owner, player, MML_HUMAN_MOTION_TRACK | MML_HUMAN_MOTION_VELOCITY, &s) ||
        s.state != MML_HUMAN_STATE_AIR || s.clip != 17 || s.time_ms != 115 || s.length_ms != 250 ||
        s.vehicle != H->frame_parent(owner, a.frame) || s.local_velocity.x != 2 ||
        s.local_velocity.y != -s.fall_speed || s.world_velocity.z != 2 || s.world_velocity.y != -s.fall_speed ||
        H->human_clear_fall_speed(owner, s.vehicle) || !H->human_clear_fall_speed(owner, player)) return 0;
    return H->human_motion_state(owner, player, 0, &s) && !s.time_ms && !s.fall_speed && !s.local_velocity.x;
}

static int filter_test(void *person, int ped, MmlHumanHit *hit, void *ctx) {
    if (ped || ctx != owner) return MML_HIT_GAME;
    if (hit->type == 42) hit->damage /= 2;
    if (hit->type == 88) return MML_HIT_TAKEN;
    if (hit->type == 86) {
        MmlHumanHit nested = *hit;
        nested.type = 88;
        nested.damage = 3;
        if (!H->human_hit(owner, person, &nested)) return MML_HIT_TAKEN;
    }
    return MML_HIT_GAME;
}

static int check_inventory(void *p, int stale) {
    MmlItem it[2] = {{0}};
    int loaded, reserve;
    if (!MML_HAS(H, item_ammo_capacity) || !MML_HAS(H, human_items) || !MML_HAS(H, give_item) ||
        !MML_HAS(H, item_id) || !MML_HAS(H, item_ammo_set) || !MML_HAS(H, human_take_item)) return 0;
    if (stale && (H->give_item(owner, previous, 1, 7, 42) || H->human_items(owner, previous, it, 1))) return 0;
    if (H->item_id("Colt") != -1 || H->item_id("ColT 19") != 1 || H->item_id("2") != 2 ||
        H->item_ammo_capacity(0, &loaded, &reserve) || !H->item_ammo_capacity(2, &loaded, &reserve) ||
        loaded != 50 || reserve != 100 || H->item_ammo_set(owner, p, 6, 3, 10)) return 0;
    if (!H->give_item(owner, p, 2, -1, -1) || !H->give_item(owner, p, 4, 0, 0) ||
        H->human_items(owner, p, NULL, 0) != 2 || H->human_items(owner, p, it, 1) != 2 ||
        it[1].id || it[0].slot != 6 || it[0].id != 2 || it[0].loaded != 50 || it[0].reserve != 100 ||
        !H->item_ammo_set(owner, p, 6, 29, -1) || H->human_items(owner, p, it, 2) != 2 ||
        it[0].loaded != 29 || it[0].reserve != 100 || it[1].id != 4 || it[1].slot != 10) return 0;
    return H->human_take_item(owner, p, 2) && H->human_take_item(owner, p, 4) &&
           !H->human_items(owner, p, NULL, 0);
}

static int world_status(const char *args, MmlReply *reply, void *user) {
    char buf[300];
    float m[16] = {0}, max = 0;
    void *player = H->human_player(owner);
    void *one[2] = {NULL, NULL};
    int total = H->humans_list(owner, one, 1);
    int pose = H->frame_world(owner, H->actor_frame(owner, player), m);
    if (!check_actor(player, previous && previous != player) || !check_frames(player) ||
        !check_inventory(player, previous && previous != player)) return 1;
    float hp = H->human_health(owner, player, &max);
    int stale = previous && previous != player && !H->actor_frame(owner, previous) &&
                H->human_health(owner, previous, NULL) < 0 && !H->human_health_set(owner, previous, 1);
    (void)args;
    (void)user;
    snprintf(buf, sizeof buf, "{\"total\":%d,\"first\":%d,\"x\":%.2f,\"health\":%.1f,\"max\":%.1f,"
             "\"money\":%d,\"stale_rejected\":%d}", total, one[0] == player && !one[1],
             pose ? m[12] : 0, hp, max, H->money(owner), stale);
    H->reply_append(reply, buf, (size_t)-1);
    return 0;
}

static int fault(const char *args, MmlReply *reply, void *user) {
    (void)args;
    (void)reply;
    (void)user;
    RaiseException(0xE0137010, 0, 0, NULL);
    return 1;
}

/* Every test target and byte belongs to this fixture DLL. */
typedef uintptr_t (__cdecl *LocalFn)(uintptr_t);
static volatile int delta = 2;
static LocalFn first, second;
__declspec(noinline) static uintptr_t local_target(uintptr_t input) { return input + delta; }
static uintptr_t local_first(uintptr_t input) { return first(input) * 2; }
static uintptr_t local_second(uintptr_t input) { return second(input) + 1; }
#ifdef _WIN64
extern uint64_t probe_mid(uint64_t a, double v);
extern unsigned char probe_site[], probe_skip[];
extern void probe_clobber(int avx);
extern uint64_t probe_vector(uint64_t a, double v, uint64_t *bits, int avx);
static unsigned mid_seen, mid_error;
static int mid_chain, mid_avx;
static void check_mid(MmlMidContext *low, void *user) {
    MmlMidContext64 *c = (MmlMidContext64 *)low;
    ++mid_seen;
    if (c->rip != (uintptr_t)probe_site || !c->rsp || c->rcx != UINT64_C(0x12344321abcde000) ||
        c->low.ecx != (uint32_t)c->rcx || c->r11 != 10 || !(c->rflags & 64)) ++mid_error;
    c->rsp = 0;
    low->esp = 0;
    probe_clobber(mid_avx);
    if (user && mid_chain) low->eax += 3;
    else if (user) c->rip = (uintptr_t)probe_skip;
    else {
        c->rax += UINT64_C(0x100000000);
        c->r11 += 2;
    }
}
static int check_mid_native(MmlMod *mod) {
    const uint64_t arg = UINT64_C(0x12344321abcde000);
    const uintptr_t site = (uintptr_t)probe_site;
    uint64_t bits[5] = {23, 45, 67, 89, 0};
    mid_seen = mid_error = mid_chain = 0;
    mid_avx = IsProcessorFeaturePresent(PF_AVX_INSTRUCTIONS_AVAILABLE);
    if (!MML_HAS(H, hook_mid) || probe_mid(arg, 7.5) != arg + 35 ||
        !H->hook_mid(mod, site, check_mid, NULL) || probe_mid(arg, 7.5) != arg + UINT64_C(0x100000025) ||
        !H->hook_mid(mod, site, check_mid, mod) || probe_mid(arg, 7.5) != arg + 5) return 0;
    mid_chain = 1;
    const uint64_t result = probe_vector(arg, 7.5, bits, mid_avx);
    return H->unhook(mod, site) && probe_mid(arg, 7.5) == arg + 35 && mid_seen == 4 && !mid_error &&
           result == arg + UINT64_C(0x100000028) && bits[4] == UINT64_C(0x3ff0000000000000) &&
           bits[0] == 23 && bits[1] == 45 && bits[2] == 67 && bits[3] == 89;
}
#endif
static int check_native(MmlMod *mod) {
    LocalFn volatile invoke = local_target;
    const uintptr_t target = (uintptr_t)local_target;
    const uintptr_t input = (uintptr_t)&delta;
    const int two = 2, three = 3;
    int value = 0;
#ifdef _WIN64
    if (!check_mid_native(mod)) return 0;
#endif
    if (!H->mem_write((uintptr_t)&value, &three, sizeof value) || value != 3 ||
        !H->code_patch(mod, input, &two, &three, sizeof two) || invoke(input) != input + 3 ||
        H->code_patch(mod, input, &three, &two, sizeof three) ||
        !H->code_patch(mod, input, NULL, NULL, 0) || invoke(input) != input + 2) return 0;
    if (!H->hook(mod, target, (void *)(uintptr_t)local_first, (void**)&first) || invoke(input) != 2 * (input + 2) ||
        !H->hook(mod, target, (void *)(uintptr_t)local_second, (void**)&second) || invoke(input) != 2 * (input + 2) + 1 ||
        !H->unhook(mod, target) || invoke(input) != input + 2) return 0;
    return 1;
}

MML_EXPORT uint32_t mml_mod_api(void) { return MML_API_VERSION; }

MML_EXPORT int mml_mod_load(const MmlHost *host, MmlMod *mod) {
    int copy = 0;
    H = host;
    owner = mod;
    thread = GetCurrentThreadId();
    if (!MML_HAS(H, post) || H->api_version != MML_API_VERSION ||
        !H->mem_read((uintptr_t)&service, &copy, sizeof copy) || copy != service ||
        !MML_HAS(H, mem_write) || !MML_HAS(H, hook) || !MML_HAS(H, unhook) ||
        !MML_HAS(H, code_patch) || (!lstrcmpA(H->mod_id(mod), "provider") && !check_native(mod)) ||
        !MML_HAS(H, config_set) || !*H->mod_data_dir(mod) || !H->mission_name() ||
        !H->subscribe(mod, MML_EVENT_CONFIG_CHANGED, on_event, NULL) ||
        H->subscribe(mod, MML_EVENT_VIEW_WORLD, on_event, NULL) ||
        !H->subscribe(mod, MML_EVENT_SERVICES_CHANGED, on_event, NULL)) return 1;
    if (MML_HAS(H, hit_filter) && !lstrcmpA(H->mod_id(mod), "provider") &&
        (!MML_HAS(H, human_hit) || !MML_HAS(H, human_invulnerable) || !H->hit_filter(mod, filter_test, mod))) return 10;
    if (MML_HAS(H, render_device) && !lstrcmpA(H->mod_id(mod), "provider")) {
        if (!MML_HAS(H, render_camera) || !H->subscribe(mod, MML_EVENT_DEVICE_RESET_BEGIN, graphics, NULL) ||
            !H->subscribe(mod, MML_EVENT_DEVICE_RESET_END, graphics, NULL) ||
            !H->subscribe(mod, MML_EVENT_PRESENT, graphics, NULL) ||
            !H->command(mod, "graphics", "scene and device callbacks", graphics_status, NULL)) return 10;
        if (MML_HAS(H, camera_project) &&
            (!MML_HAS(H, camera_ray) || !MML_HAS(H, camera_provider) || !MML_HAS(H, camera_projection_state) ||
             !MML_HAS(H, camera_action_send) || !MML_HAS(H, camera_action_capture) ||
             !H->command(mod, "camera", "camera test", choose, NULL) ||
             !H->subscribe(mod, MML_EVENT_RENDER_BEGIN, graphics, NULL) ||
             !H->subscribe(mod, MML_EVENT_RENDER_WORLD, graphics, NULL) ||
             !H->subscribe(mod, MML_EVENT_RENDER_END, graphics, NULL))) return 11;
    }
    if (!lstrcmpA(H->mod_id(mod), "paired")) {
        uint64_t request = 0x1234567887654321ull;
        MmlChannel *tx = H->channel_open(mod, "request", 8);
        response = H->channel_open(mod, "reply", 8);
        if (!tx || !response || !H->channel_write(tx, &request, sizeof request) ||
            !H->command(mod, "answer", "channel answer", answer, NULL)) return 9;
    }
    if (MML_HAS(H, hotkey) &&
        (!MML_HAS(H, key_pressed) || !MML_HAS(H, action_pressed) || H->key_code("F8") != 0x42 ||
         H->hotkey(mod, "Ctrl+Unknown", shortcut, &bare) ||
         !H->hotkey(mod, "F8", shortcut, &bare) || !H->hotkey(mod, "Ctrl+F8", shortcut, &shortcuts) ||
         !H->hotkey(mod, "Ctrl+F8", shortcut, &shortcuts) || !H->command(mod, "input", "input samples", inputs, NULL))) return 8;
    if (MML_HAS(H, draw_text)) {
        float width;
        if (!MML_HAS(H, draw_text_width) || !MML_HAS(H, draw_rect) || !MML_HAS(H, draw_line) ||
            !H->subscribe(mod, MML_EVENT_FRAME, on_event, NULL)) return 5;
        width = H->draw_text_width(0, 20, "abcd");
        if (!(width > 39.99f && width < 40.01f)) return 6;
    }
    if (MML_HAS(H, file_read) && !lstrcmpA(H->mod_id(mod), "provider")) {
        char data[8] = {0}, name[512];
        if (!MML_HAS(H, file_source) || !MML_HAS(H, file_add) ||
            !H->file_add(mod, "maps/test.bin", "config.json") ||
            !H->file_source("maps/test.bin", name, sizeof name) ||
            H->file_read(mod, "maps/test.bin", data, sizeof data, 0) <= 8 || data[0] != '{' ||
            H->file_read(mod, "maps/test.bin", NULL, 0, MML_FILE_GAME) != -1) return 7;
    }
    missionSupported = H->subscribe(mod, MML_EVENT_MISSION_TICK, on_event, NULL);
    if (MML_HAS(H, human_player) &&
        (!MML_HAS(H, frame_world) || !MML_HAS(H, human_health_set) || !MML_HAS(H, money) ||
         !H->subscribe(mod, MML_EVENT_MISSION_LOADED, on_event, NULL) ||
         !H->command(mod, "world", "world SDK probe", world_status, NULL))) return 4;
    if (!H->command(mod, "status", "probe state", status, NULL)) return 2;
    if (!lstrcmpA(H->mod_id(mod), "provider")) {
        if (!H->service_publish(mod, "probe.test", 2, &service) ||
            H->service_find("probe.test", 3, NULL) ||
            !H->command(mod, "fault", "exercise SEH cleanup", fault, NULL)) return 3;
    }
    H->post(mod, on_post, &service);
    return 0;
}
