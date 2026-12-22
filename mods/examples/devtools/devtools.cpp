// devtools: the developer's switches, for whoever writes missions and mods (both builds): the player kept from harm,
// a weapon that never runs dry, flying, a free camera, the field of view, the game's HUD hidden. A port of pet1kk's
// Developer Tools (MafiaModLoader PR 2, a standalone ASI for 1.2) onto the host SDK in 1.2 and 1.0.
//
// - god (human_invulnerable): the game's harm (C_human::Hit: bullets, blows, explosions, cars, falls) not run for him.
// - infinite_ammo: the weapon in his hand filled to its magazine and its usual reserve every tick (item_ammo_set,
//   the sizes from the game's items table).
// - fly (F2): he moves where the camera looks, Forwards, Backwards, Left, Right as on foot, Jump up, Crouch down,
//   Walk/Run three times as fast, the mouse wheel's Cycle Up / Cycle Down the speed; every binding of each action
//   The kinematic service suspends native movement and jumping and accepts a world position on each tick.
// - freecam (F3): the frame drawn from a camera of the mod's (camera_provider): the mouse turns it as it turns the
//   player (the options' sensitivity; Aim X, Aim Y kept from the game: the player stands), the same keys move it;
//   the game's camera, the aim and the sound stay.
// - fov: the field of view the game draws with (game_camera_fov), 0 the game's own.
// - hide_hud (F4): the game's HUD not drawn (hud_game); the menus, the console and the mods' drawing stay.
//
// Settings: config.json, the game's Options > Mods > Developer tools. Command: devtools.state.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include "mml/mml.h"

namespace {
const MmlHost *H;
MmlMod *M;
void *g_followCar;

struct V { float x, y, z; };
V operator+(V a, V b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
V operator-(V a, V b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V operator*(V a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float Len(V a) { return std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z); }
V Norm(V a) { float l = Len(a); return l > 1e-6f ? a * (1 / l) : a; }

struct Settings {
    bool god = false, ammo = false, fly = false, freecam = false, hideHud = false;
    bool wireframe = false, scriptDebug = false;
    float flySpeed = 10, camSpeed = 10, fov = 0, mouse = 1;
} S;

void *Player() { return H->human_player(M); }
bool PlayerPos(V *out) {
    MmlVec3 p;
    if (!H->actor_world_position(M, Player(), &p)) return false;
    *out = {p.x, p.y, p.z};
    return true;
}

// ---- the game's actions, as the player gives them
int g_aForwards, g_aBackwards, g_aLeft, g_aRight, g_aJump, g_aCrouch, g_aRun, g_aAimX, g_aAimY, g_aCycleUp, g_aCycleDown;
float Held(int slot) { return slot >= 0 ? H->action_held(slot) : 0; }
float Pressed(int slot) { return slot >= 0 ? H->action_pressed(slot) : 0; }
void Capture(int slot, bool on) { if (slot >= 0) H->action_capture(M, slot, on ? 1 : 0); }

// The move the keys ask for: forward along `fwd`, aside along the horizontal right, up and down the world's.
V Wanted(V fwd, float *fast) {
    V right = Norm(V{fwd.z, 0, -fwd.x});   // (left-handed, y up: right = up x forward)
    V m = fwd * (Held(g_aForwards) - Held(g_aBackwards)) + right * (Held(g_aRight) - Held(g_aLeft));
    m.y += Held(g_aJump) - Held(g_aCrouch);
    *fast = Held(g_aRun) > 0.5f ? 3.0f : 1.0f;
    float l = Len(m);
    return l > 1 ? m * (1 / l) : m;
}
void SpeedKeys(float *speed, bool allowStop) {
    if (Pressed(g_aCycleUp) > 0)
        *speed = allowStop && *speed < 1.0f ? 1.0f : (std::min)(*speed * 1.25f, 300.0f);
    if (Pressed(g_aCycleDown) > 0)
        *speed = allowStop && *speed <= 1.0f ? 0.0f : (std::max)(*speed / 1.25f, 1.0f);
}

// ---- flying
void *g_flyFor;
V g_flyPos;
void FlightCapture(bool enabled) {
    for (int action : {g_aJump, g_aCrouch, g_aCycleUp, g_aCycleDown}) Capture(action, enabled);
}
void EndFlight() {
    if (!g_flyFor) return;
    H->human_kinematic(M, g_flyFor, 0);
    g_flyFor = nullptr;
    FlightCapture(false);
    H->log(M, MML_LOG_INFO, "flying off");
}

void FlyTick(float dt) {
    void *p = Player();
    if (g_flyFor && (g_flyFor != p || !S.fly || S.freecam || g_followCar)) EndFlight();
    if (!p || !S.fly || S.freecam || g_followCar) return;
    if (!g_flyFor) {
        if (!PlayerPos(&g_flyPos) || !H->human_kinematic(M, p, 1)) return;
        g_flyFor = p;
        FlightCapture(true);
        H->log(M, MML_LOG_INFO, "flying on");
    }
    float o[3], d[3];
    V fwd{0, 0, 1};
    if (H->camera_ray(M, 400, 300, o, d)) fwd = Norm(V{d[0], d[1], d[2]});
    SpeedKeys(&S.flySpeed, false);
    float fast = 1;
    V m = Wanted(fwd, &fast);
    g_flyPos = g_flyPos + m * (S.flySpeed * fast * (std::min)(dt, 0.1f));
    const MmlVec3 world{g_flyPos.x, g_flyPos.y, g_flyPos.z};
    if (!H->human_kinematic_move(M, p, &world)) EndFlight();
}

// ---- the free camera
V g_camPos;
float g_yaw, g_pitch;
bool g_camOn;
bool g_carSpace;
int g_forwardKey, g_backKey, g_leftKey, g_rightKey, g_upKey, g_downKey;
struct CarBasis {
    V origin, right, up, forward;
    V worldDir(V v) const { return right*v.x + up*v.y + forward*v.z; }
    V localDir(V v) const {
        auto dot = [v](V a) { return a.x*v.x + a.y*v.y + a.z*v.z; };
        return {dot(right), dot(up), dot(forward)};
    }
} g_carBasis;
bool ReadBasis(void *car, CarBasis *basis) {
    float m[16];
    void *frame = car ? H->actor_frame(M, car) : nullptr;
    if (!frame || !H->frame_world(M, frame, m)) return false;
    auto axis = [&m](int i) -> V { return {m[i], m[i+1], m[i+2]}; };
    *basis = {axis(12), Norm(axis(0)), Norm(axis(4)), Norm(axis(8))};
    return Len(basis->right) > .99f && Len(basis->up) > .99f && Len(basis->forward) > .99f;
}
V Look() {
    const float cp=std::cos(g_pitch);
    return {std::sin(g_yaw)*cp,-std::sin(g_pitch),std::cos(g_yaw)*cp};
}
void SetLook(V d) {
    g_yaw=std::atan2(d.x,d.z);
    g_pitch=-std::asin(std::clamp(d.y,-1.f,1.f));
}
void FollowKey(void *) {
    if (g_followCar) { g_followCar=nullptr; return; }
    if (!Player()) return;
    void *car=H->player_car(M);
    CarBasis check;
    if (ReadBasis(car,&check)) g_followCar=car;
}
void MovementCapture(bool on) {
    for (int a : {g_aForwards,g_aBackwards,g_aLeft,g_aRight,g_aJump,g_aCrouch,g_aRun})
        if (a>=0) H->camera_action_capture(M,a,on);
}
using Clock = std::chrono::steady_clock;
Clock::time_point g_camLast;
int PlaceCamera(MmlViewCamera *c, void *) {
    if (!g_camOn) return 0;
    V fwd=Look(), eye=g_camPos, up{0,1,0};
    if (g_carSpace) {
        // Use the car pose for this draw, including body roll and suspension pitch.
        if (g_followCar) ReadBasis(g_followCar,&g_carBasis);
        fwd=g_carBasis.worldDir(fwd);
        up=g_carBasis.up;
        eye=g_carBasis.origin+g_carBasis.worldDir(eye);
    }
    c->world[4]=up.x; c->world[5]=up.y; c->world[6]=up.z;
    c->world[8]=fwd.x; c->world[9]=fwd.y; c->world[10]=fwd.z;
    c->world[12]=eye.x; c->world[13]=eye.y; c->world[14]=eye.z;
    c->flags |= MML_VIEW_OWN_SECTOR;
    return 1;
}
void CameraTick() {
    const int state = H->mission_state();   // (kept under the pause menu: the camera stays where it was)
    const bool want = (S.freecam || g_followCar) && (state == MML_MISSION_RUNNING || state == MML_MISSION_PAUSED);
    if (want != g_camOn) {
        g_camOn = want;
        if (want) {   // from where the game's camera is, looking where it looks
            float o[3], d[3];
            if (!H->camera_ray(M, 400, 300, o, d)) { g_camOn = false; return; }
            g_camPos = {o[0], o[1], o[2]};
            g_yaw = std::atan2(d[0], d[2]);
            g_pitch = -std::asin((std::max)(-1.0f, (std::min)(1.0f, d[1])));
            g_camLast = Clock::now();
        }
        if (!H->camera_provider(M, -10, want ? PlaceCamera : nullptr, nullptr)) { g_camOn = false; return; }
        g_carSpace=false;
        if (want) {
            MovementCapture(!g_followCar);
            for (int a : {g_aAimX,g_aAimY,g_aCycleUp,g_aCycleDown})
                if (a>=0) H->camera_action_capture(M,a,1);
        }
        H->log(M, MML_LOG_INFO, "free camera %s", want ? "on" : "off");
    }
    if (!g_camOn) return;
    if (g_followCar && !g_carSpace && ReadBasis(g_followCar,&g_carBasis)) {
        g_camPos=g_carBasis.localDir(g_camPos-g_carBasis.origin);
        SetLook(g_carBasis.localDir(Look()));
        g_carSpace=true;
        MovementCapture(false);
    } else if (!g_followCar && g_carSpace) {
        g_camPos=g_carBasis.origin+g_carBasis.worldDir(g_camPos);
        SetLook(g_carBasis.worldDir(Look()));
        g_carSpace=false;
        MovementCapture(true);
    }
    const auto now = Clock::now();
    const float dt = std::min(std::chrono::duration<float>(now - g_camLast).count(), 0.1f);
    g_camLast = now;
    const float nativeScale = H->aim_axis_scale();
    const float turn = (nativeScale > 0 ? nativeScale : 2.45f) * S.mouse;
    g_yaw += Held(g_aAimX) * turn;
    g_pitch = (std::max)(-1.5f, (std::min)(1.5f, g_pitch + Held(g_aAimY) * turn));
    const float cp = std::cos(g_pitch);
    V fwd{std::sin(g_yaw) * cp, -std::sin(g_pitch), std::cos(g_yaw) * cp};
    SpeedKeys(&S.camSpeed, true);
    float fast = 1;
    V m;
    if (g_carSpace) {
        auto key=[](int code){return H->key_down(code)?1.f:0.f;};
        V right=Norm(V{fwd.z,0,-fwd.x});
        m=fwd*(key(g_forwardKey)-key(g_backKey))+right*(key(g_rightKey)-key(g_leftKey));
        m.y+=key(g_upKey)-key(g_downKey);
        if (Len(m)>1) m=Norm(m);
    } else m=Wanted(fwd,&fast);
    g_camPos = g_camPos + m * (S.camSpeed * fast * dt);
}

// ---- the player kept from harm, his weapon kept full
void *g_godFor;   // the player held invulnerable (a new mission makes a new player)
void GodTick() {
    void *p = Player();
    if (g_godFor && (g_godFor != p || !S.god)) {
        if (g_godFor == p) H->human_invulnerable(M, p, 0);
        g_godFor = nullptr;
    }
    if (S.god && p && !g_godFor && H->human_invulnerable(M, p, 1) == 1) g_godFor = p;
}
void AmmoTick() {
    void *p = Player();
    if (!S.ammo || !p) return;
    MmlItem items[MML_SLOT_COUNT];
    const int n = H->human_items(M, p, items, MML_SLOT_COUNT);
    for (int i = 0; i < n && i < MML_SLOT_COUNT; i++) {
        const MmlItem &it = items[i];
        int magazine, reserve;
        if (it.slot != MML_SLOT_HAND || !H->item_ammo_capacity(it.id, &magazine, &reserve)) continue;
        if (magazine <= 0 || magazine > 10000) continue;   // (not a weapon that is loaded)
        const int loaded = it.loaded < magazine ? magazine : -1, keep = reserve > 0 && it.reserve < reserve ? reserve : -1;
        if (loaded >= 0 || keep >= 0) H->item_ammo_set(M, p, MML_SLOT_HAND, loaded, keep);
    }
}

// ---- the settings
struct DebugLine { std::string text; float seconds; };
std::deque<DebugLine> g_debugLines;

void Toggle(const char *key, bool *v) {
    *v = !*v;
    H->config_set(M, key, *v ? "true" : "false");
}
void ReadSettings() {
    S.god = H->config_number(M, "god", 0) != 0;
    S.ammo = H->config_number(M, "infinite_ammo", 0) != 0;
    S.fly = H->config_number(M, "fly", 0) != 0;
    S.freecam = H->config_number(M, "freecam", 0) != 0;
    S.hideHud = H->config_number(M, "hide_hud", 0) != 0;
    S.wireframe = H->config_number(M, "wireframe", 0) != 0;
    S.scriptDebug = H->config_number(M, "script_debug", 0) != 0;
    if (!S.scriptDebug) g_debugLines.clear();
    H->scene_wireframe(M, S.wireframe ? 1 : 0);
    S.flySpeed = static_cast<float>(H->config_number(M, "fly_speed", 10));
    S.camSpeed = (std::max)(0.0f, static_cast<float>(H->config_number(M, "freecam_speed", 10)));
    S.mouse = static_cast<float>(H->config_number(M, "mouse", 1));
    S.fov = static_cast<float>(H->config_number(M, "fov", 0));
    H->hotkey(M, H->config_string(M, "fly_hotkey", "F2"), [](void *) { Toggle("fly", &S.fly); }, nullptr);
    H->hotkey(M, H->config_string(M, "freecam_hotkey", "F3"), [](void *) {
        if (g_followCar) { g_followCar=nullptr; if (!S.freecam) Toggle("freecam",&S.freecam); }
        else Toggle("freecam",&S.freecam);
    }, nullptr);
    H->hotkey(M,H->config_string(M,"car_freecam_hotkey","Ctrl+F3"),FollowKey,nullptr);
    H->hotkey(M, H->config_string(M, "hud_hotkey", "F4"), [](void *) { Toggle("hide_hud", &S.hideHud); }, nullptr);
    H->hud_game(M, S.hideHud ? 0 : 1);
    H->game_camera_fov(M, S.fov >= 20 ? S.fov * 0.0174533f : 0);
}

void OnTick(const MmlEvent *ev, void *) {
    GodTick();
    AmmoTick();
    FlyTick(ev->dt);
    for (auto &line : g_debugLines) line.seconds -= ev->dt;
    while (!g_debugLines.empty() && g_debugLines.front().seconds <= 0) g_debugLines.pop_front();
}
void OnFrame(const MmlEvent *, void *) {
    CameraTick();
    const int st = H->mission_state();   // (a line of the HUD's layer: the pause menu is drawn over it)
    if (st != MML_MISSION_RUNNING && st != MML_MISSION_PAUSED) return;
    if (!g_debugLines.empty()) {
        H->draw_rect(M, 14, 220, 520, 12 + 16 * static_cast<float>(g_debugLines.size()), 0xD0202430, 1);
        float y = 226;
        for (const auto &line : g_debugLines) {
            H->draw_text(M, 22, y, 13, 0xFFF0F4FF, MML_FONT_SMALL, 0, line.text.c_str());
            y += 16;
        }
    }
    if (!g_flyFor && !g_camOn) return;
    char line[96];
    const char *label=g_carSpace?"car camera":g_camOn?"free camera":"flying";
    snprintf(line,sizeof line,"%s  %.0f m/s",label,g_camOn?S.camSpeed:S.flySpeed);
    H->draw_text(M, 400, 560, 14, 0xE0FFD040u, MML_FONT_SMALL, MML_DRAW_CENTER, line);
}
void OnEvent(const MmlEvent *ev, void *) {
    if (ev->type == MML_EVENT_CONFIG_CHANGED) ReadSettings();
    if (ev->type == MML_EVENT_SCRIPT_DEBUG_TEXT && S.scriptDebug && ev->name) {
        if (g_debugLines.size() == 8) g_debugLines.pop_front();
        g_debugLines.push_back({ev->name, 8.0f});
    }
    if (ev->type == MML_EVENT_MISSION_CLOSE) {   // (the next mission's player is a new one)
        g_followCar=nullptr;
        g_godFor = nullptr;
        EndFlight();
        g_debugLines.clear();
    }
    if (ev->type == MML_EVENT_ACTOR_DESTROYED && ev->actor == g_flyFor) EndFlight();
    if (ev->type == MML_EVENT_ACTOR_DESTROYED && ev->actor == g_followCar) g_followCar=nullptr;
}

int State(const char *, MmlReply *reply, void *) {
    V p{};
    const bool have = PlayerPos(&p);
    char b[512];
    const V eye=g_carSpace?g_carBasis.origin+g_carBasis.worldDir(g_camPos):g_camPos;
    snprintf(b, sizeof b,
             "{\"god\":%s,\"invulnerable\":%s,\"infinite_ammo\":%s,\"flying\":%s,\"fly_speed\":%.1f,\"freecam\":%s,"
             "\"freecam_speed\":%.3f,\"car_attached\":%s,\"camera\":[%.2f,%.2f,%.2f],\"hud_shown\":%s,\"fov\":%.0f,\"hooks\":%s,\"player\":%s}",
             S.god ? "true" : "false", g_godFor ? "true" : "false", S.ammo ? "true" : "false", g_flyFor ? "true" : "false", S.flySpeed,
             g_camOn ? "true" : "false", S.camSpeed, g_carSpace?"true":"false",eye.x,eye.y,eye.z,H->hud_game(M,-1)==1?"true":"false",S.fov,
             g_flyFor ? "true" : "false", have ? "true" : "false");
    H->reply_append(reply, b, strlen(b));
    return 0;
}
} // namespace

MML_EXPORT uint32_t mml_mod_api(void) { return MML_API_VERSION; }

MML_EXPORT int mml_mod_load(const MmlHost *host, MmlMod *mod) {
    H = host;
    M = mod;
    if (!MML_HAS(host, player_car) || !MML_HAS(host, aim_axis_scale) ||
        !MML_HAS(host, human_kinematic) || !MML_HAS(host, human_kinematic_move) ||
        !MML_HAS(host, game_camera_fov) || !MML_HAS(host, scene_wireframe)) return 1;
    g_forwardKey=host->key_code("I"); g_backKey=host->key_code("K");
    g_leftKey=host->key_code("J"); g_rightKey=host->key_code("L");
    g_upKey=host->key_code("U"); g_downKey=host->key_code("O");
    g_aForwards = host->action_slot("Forwards");
    g_aBackwards = host->action_slot("Backwards");
    g_aLeft = host->action_slot("Left");
    g_aRight = host->action_slot("Right");
    g_aJump = host->action_slot("Jump");
    g_aCrouch = host->action_slot("Crouch");
    g_aRun = host->action_slot("Walk/Run");
    g_aAimX = host->action_slot("Aim X");
    g_aAimY = host->action_slot("Aim Y");
    g_aCycleUp = host->action_slot("Cycle Up");
    g_aCycleDown = host->action_slot("Cycle Down");
    ReadSettings();
    host->subscribe(mod, MML_EVENT_MISSION_TICK, OnTick, nullptr);
    host->subscribe(mod, MML_EVENT_FRAME, OnFrame, nullptr);
    host->subscribe(mod, MML_EVENT_CONFIG_CHANGED, OnEvent, nullptr);
    host->subscribe(mod, MML_EVENT_MISSION_CLOSE, OnEvent, nullptr);
    host->subscribe(mod, MML_EVENT_ACTOR_DESTROYED, OnEvent, nullptr);
    host->subscribe(mod, MML_EVENT_SCRIPT_DEBUG_TEXT, OnEvent, nullptr);
    host->command(mod, "state", "the switches and what they do now: god, infinite_ammo, flying, freecam, the HUD, fov", State, nullptr);
    host->log(mod, MML_LOG_INFO, "devtools loaded (game %s)", host->game_build());
    return 0;
}

MML_EXPORT void mml_mod_unload(MmlMod *) {
    // (the loader takes back what is the mod's: its hooks, captures, camera, field of view, the HUD and the
    // invulnerable player)
}
