#include "mml/mml.h"
#include "../getup_clearance.h"
#include "json.hpp"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d11.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <vector>

#ifdef MML_TEST_PACING
#include <cstdio>
extern "C" int SamplePacingC(const MmlHost *, MmlMod *, MmlPacingState *);
#endif

namespace {
using json = nlohmann::json;
const MmlHost *H;
MmlMod *M;
int aimSlot, remaining, accepted, eyes[2];
float amount, rawPeak;
struct Eye { unsigned draws; float eye[3], horizontalOffset; bool texture; } observations[2];
unsigned stereoFrames;
int trackedFrames;
MmlRagdollGrip tracked;

MmlVec3 Vec(const json &j) { return {j.at(0),j.at(1),j.at(2)}; }
json Vec(MmlVec3 v) { return {v.x, v.y, v.z}; }
void *Actor(const json &p, const char *key) {
    return reinterpret_cast<void *>(std::strtoull(p.value(key, "0").c_str(), nullptr, 16));
}
int Reply(MmlReply *reply, const json &value) {
    const auto text = value.dump();
    H->reply_append(reply, text.c_str(), text.size());
    return 0;
}

#ifdef MML_TEST_PACING
#include "pacing_trace.h"
int Pacing(const char *args, MmlReply *reply, void *) {
    auto p = json::parse(args);
    json r;
    if (p.contains("loops")) {
        MmlPacingPolicy q{p.value("size", unsigned(sizeof(MmlPacingPolicy))),
                          p.value("loops", 0u), p.value("cap", 0u), p.value("reserved", 0u)};
        r["ok"] = H->pacing_policy(M, q.loops ? &q : nullptr);
    }
    MmlPacingState s{};
    if (!SamplePacingC(H, M, &s)) return Reply(reply, {{"error", "C state unavailable"}});
    r["owned"] = s.owned;
    r["supported"] = s.supported;
    r["loops"] = s.policy.loops;
    r["cap"] = s.policy.max_fps;
    r["generation"] = s.generation;
    r["frames"] = s.frames;
    r["steps"] = s.steps;
    r["elapsed_ms"] = s.elapsed_ms;
    r["loop"] = s.loop;
    r["active"] = s.active;
    r["step_ms"] = s.step_ms;
    r["duration_ns"] = s.duration_ns;
    r["carry_ms"] = s.carry_ms;
    r["sub_ms_frames"] = s.sub_ms_frames;
    r["actor_steps"] = s.actor_steps;
    r["small_rotations"] = s.small_rotations;
    r["fps"] = s.fps;
    return Reply(reply, r);
}
#endif

int Loading(const char *args, MmlReply *reply, void *) {
    auto p = json::parse(args);
    json r;
    if (p.contains("mask")) {
        MmlLoadingPolicy q{};
        q.size = sizeof q;
        q.mask = p.at("mask");
        q.disabled = p.value("disabled", 0u);
        q.block_us = p.value("budget", 0u);
        q.near_m = p.value("radius", 0.f);
        r["ok"] = H->loading_policy(M, q.mask ? &q : nullptr);
    }
    MmlLoadingState s{};
    s.size = sizeof s;
    if (!H->loading_state(M, &s)) return Reply(reply, {{"error", "state unavailable"}});
    r.update({{"supported", s.supported}, {"owned", s.owned}, {"claimed", s.claimed},
              {"disabled", s.policy.disabled}, {"active", s.active_disabled},
              {"budget", s.policy.block_us}, {"radius", s.policy.near_m},
              {"ram", s.ram_bytes}, {"files", s.ram_files}, {"reads", s.reads}, {"hits", s.ram_reads},
              {"ready", s.ram_ready}, {"models", s.model_ready}, {"pending", s.model_pending},
              {"images", s.textures}, {"used", s.models_used}, {"actors", s.actors_used},
              {"commands", s.commands_used}, {"placements", s.placements_used}, {"stock", s.allocations_used},
              {"control", s.control_ms}, {"first", s.first_ms}, {"controlled", s.controlled_frame_ms},
              {"tick", s.first_tick}, {"lights", s.lights_queued}, {"failed", s.lights_failed},
              {"batches", s.block_batches}, {"blocks", s.blocks_loaded}});
    if (p.contains("read") && MML_HAS(H, loading_read)) {
        auto name = p.at("read").get<std::string>();
        uint32_t length = 0;
        unsigned char bytes[8]{};
        const auto n = p.value("count", 8u);
        r["read"] = n <= sizeof bytes && H->loading_read(M, name.c_str(), p.value("offset", 0u),
                                                        n ? bytes : nullptr, n, &length);
        r["length"] = length;
        r["bytes"] = bytes;
    }
    if (p.contains("find") && MML_HAS(H, loading_model) && MML_HAS(H, loading_prioritize)) {
        const bool pending = p.value("find", "") == "pending";
        for (unsigned i = 0; i < s.model_count; ++i) {
            MmlLoadingModel model{};
            model.size = sizeof model;
            if (!H->loading_model(M, i, &model) || !(pending ? model.pending : model.ready)) continue;
            r["model"] = model.path;
            r["priority"] = H->loading_prioritize(M, model.path);
            break;
        }
    }
    return Reply(reply, r);
}

int MainCamera(MmlViewCamera *, void *) { return 1; }
int EyeCamera(MmlViewCamera *camera, void *side) {
    const float sign = *static_cast<const int *>(side) == eyes[0] ? -1.f : 1.f;
    for (int i = 0; i < 3; ++i) camera->world[12+i] += camera->world[i] * sign * .032f;
    camera->tan_left = .87f - .11f * sign;
    camera->tan_right = .87f + .11f * sign;
    camera->tan_down = .8f;
    camera->tan_up = .9f;
    return 1;
}
int stereoPass, backdrop, removePlace, removeWorld, removePass;
unsigned skyFrames, worldDraws[3], viewPasses[3], visibilityChecks[4], visibilityErrors;
bool checkVisibility;
int initialVisibility;

int SkyCamera(MmlViewCamera *camera, void *) {
    camera->flags |= MML_VIEW_SKY_ONLY;
    return 1;
}
int TemporaryCamera(MmlViewCamera *, void *id) {
    if (id == &removePlace) H->scene_view_remove(M, removePlace);
    return 1;
}
void *VehicleModel() {
    void *car = H->player_car(M);
    return car ? H->actor_frame(M, car) : nullptr;
}
void ObserveView(const MmlEvent *e, void *) {
    const bool aux = e->type == MML_EVENT_VIEW_WORLD;
    if (aux && removeWorld && e->view == removeWorld) H->scene_view_remove(M, removeWorld);
    if (!checkVisibility || !e->world) return;
    int slot = e->type == MML_EVENT_RENDER_END ? 3 : 2;
    if (aux) {
        slot = e->view == eyes[0] ? 0 : e->view == eyes[1] ? 1 : 2;
        if (slot < 2 || e->view == backdrop) ++worldDraws[slot];
        if (slot == 2) return;
    }
    const int want[] = {0, 1, !initialVisibility, initialVisibility};
    const int on = H->frame_is_on(M, VehicleModel());
    if (on != want[slot]) ++visibilityErrors;
    ++visibilityChecks[slot];
}
void ObserveStereo(const MmlGfxFrame *frame, void *) {
    if (frame->in_view) {
        if (removePass && frame->in_view == removePass) H->scene_view_remove(M, removePass);
        if (checkVisibility && frame->color && frame->depth && frame->target) {
            for (int i = 0; i < 2; ++i) if (frame->in_view == eyes[i]) ++viewPasses[i];
            if (frame->in_view == backdrop) ++viewPasses[2];
        }
        return;
    }
    unsigned fresh = 0;
    for (unsigned i = 0; i < frame->view_count; ++i) {
        const auto &v = frame->views[i];
        if (backdrop && v.handle == backdrop && v.fresh && v.color_texture && v.depth) ++skyFrames;
        for (int e = 0; e < 2; ++e) {
            if (!eyes[e] || v.handle != eyes[e] || !v.fresh) continue;
            observations[e] = {v.frames, {v.eye[0],v.eye[1],v.eye[2]}, v.proj[8], v.color_texture != nullptr};
            fresh |= 1u << e;
        }
    }
    if (fresh == 3) ++stereoFrames;
}
void Frame(const MmlEvent *, void *) {
    rawPeak = std::max(rawPeak, std::abs(H->action_held(aimSlot)));
    if (remaining > 0) {
        --remaining;
        accepted += H->camera_action_send(M, aimSlot, amount, 0);
    }
    if (trackedFrames > 0) {
        --trackedFrames;
        if (!H->ragdoll_grip(M, &tracked)) trackedFrames = 0;
    }
}

int Camera(const char *args, MmlReply *reply, void *) {
    const auto p = json::parse(args);
    if (p.contains("on")) {
#ifdef MML_TEST_PACING
        if (motion::watchingCamera) return 1;
#endif
        if (!H->camera_provider(M, 100, p["on"].get<bool>() ? MainCamera : nullptr, nullptr)) return 1;
#ifdef MML_TEST_PACING
        motion::selectedCamera = p["on"].get<bool>();
#endif
    }
    if (p.contains("capture")) H->action_capture(M, aimSlot, p["capture"].get<bool>());
    if (p.contains("held")) {
        amount = p["held"];
        remaining = p.value("frames", 12);
        accepted = 0;
        rawPeak = 0;
    }
    return Reply(reply, {{"accepted", accepted}, {"remaining", remaining}, {"raw_peak", rawPeak}});
}
int ShadowProbe(const char *args, MmlReply *reply, void *) {
    const auto p = json::parse(args);
    const auto mode = p.value("mode", "scene");
    const auto center = Vec(p.at("center"));
    const MmlShadowSettings settings{1024, 60.f, .05f};
    const int light = MML_SHADOW_SUN;
    int accepted = 0;
    if (mode == "scene")
        accepted = H->shader_shadows_from(M, &settings, MML_SHADOW_SCENE);
    if (mode == "band")
        accepted = H->shader_shadows_fit(M, &settings, light, center.y - 2.f, center.y + 2.f);
    if (mode == "surface") {
        float a = center.x - 24.f, b = center.x + 24.f, y = center.y, c = center.z - 24.f, d = center.z + 24.f;
        const float corners[] = {a,y,c, a,y,d, b,y,d, a,y,c, b,y,d, b,y,c};
        accepted = H->shader_shadows_surface(M, &settings, light, corners, 2, .5f);
    }
    const bool bad = H->shader_shadows_from(M, &settings, -3) ||
        H->shader_shadows_fit(M, &settings, light, 3.f, 2.f) ||
        H->shader_shadows_surface(M, &settings, light, nullptr, 1, .5f);
    return Reply(reply, {{"ok", accepted != 0 && !bad}});
}

int Stereo(const char *args, MmlReply *reply, void *) {
    const auto p = json::parse(args);
#ifdef MML_TEST_PACING
    // Asking for clocks and observing a camera must leave the graphics
    // path unchanged. Only a stereo test needs the additional D3D11 pass.
    if (p.value("start", false) && !stereoPass) {
        stereoPass = H->gfx_pass(M, 500, ObserveStereo, nullptr);
        if (!stereoPass) return 1;
    }
#endif
    if (p.value("start", false)) for (auto &id : eyes) if (!id) id = H->scene_view(M, 320, 256, EyeCamera, &id);
    if (p.value("exercise", false) && !checkVisibility) {
        if (!MML_HAS(H, scene_view_features) || !(H->scene_view_features(M) & MML_VIEW_SKY_ONLY) ||
            !MML_HAS(H, gfx_pass_views) || !MML_HAS(H, frame_view_on) || !MML_HAS(H, frame_is_on) ||
            !MML_HAS(H, player_car) || !MML_HAS(H, actor_frame) || !eyes[0] || !eyes[1]) return 1;
        void *model = VehicleModel();
        if (!model || (initialVisibility = H->frame_is_on(M, model)) < 0 ||
            !H->frame_view_on(M, model, eyes[0], 0) || !H->frame_view_on(M, model, eyes[1], 1) ||
            !H->frame_view_on(M, model, 0, !initialVisibility) ||
            !H->gfx_pass_views(M, stereoPass, 1)) return 1;
        backdrop = H->scene_view(M, 216, 128, SkyCamera, nullptr);
        for (auto *id : {&removePlace, &removeWorld, &removePass})
            *id = H->scene_view(M, 160, 128, TemporaryCamera, id);
        if (!backdrop || !removePlace || !removeWorld || !removePass ||
            !H->subscribe(M,MML_EVENT_VIEW_WORLD,ObserveView,nullptr) ||
            !H->subscribe(M,MML_EVENT_RENDER_WORLD,ObserveView,nullptr) ||
            !H->subscribe(M,MML_EVENT_RENDER_END,ObserveView,nullptr)) return 1;
        checkVisibility = true;
    }
    json views = json::array();
    for (int i = 0; i < 2; ++i) {
        const auto &v = observations[i];
        views.push_back({{"handle", eyes[i]}, {"draws", v.draws}, {"eye", v.eye},
                         {"projection_x", v.horizontalOffset}, {"texture", v.texture}});
    }
    return Reply(reply, {{"frames", stereoFrames}, {"views", views}, {"sky", backdrop}, {"sky_frames", skyFrames},
                         {"world", worldDraws}, {"passes", viewPasses}, {"visibility", visibilityChecks},
                         {"errors", visibilityErrors}});
}
int Wheels(const char *args, MmlReply *reply, void *) {
    const auto p = json::parse(args);
    auto *car = Actor(p,"car");
    MmlCarDynamics body{sizeof body};
    if (!H->car_dynamics(M, car, &body)) return Reply(reply, {{"ok",false}});
    if (p.contains("impulse")) {
        const auto dv = Vec(p["impulse"]);
        H->car_add_velocity(M, car, &dv, nullptr);
    }
    json wheels = json::array();
    for (int i = 0; i < 16; ++i) {
        MmlWheelContact sample{sizeof sample};
        if (!H->car_wheel_contact(M,car,i,&sample)) break;
        wheels.push_back({{"flags",sample.flags},{"material",sample.material},{"point",Vec(sample.point)},
                          {"normal",Vec(sample.normal)},{"velocity",Vec(sample.velocity)},{"rolling",Vec(sample.rolling)},
                          {"load",sample.suspension_force},{"force",Vec(sample.tire_force)},{"slip",sample.slip_sine}});
    }
    return Reply(reply, {{"ok",true},{"velocity",Vec(body.velocity)},{"wheels",wheels}});
}
struct DriveProbe {
    unsigned steps, inTick, maxSteps, contacts, invalid, airborne, grounded, bypassed, legacy;
    float peakForce, maxDt, peakImpact;
    const char *failure;
    float badDt;
    unsigned badStep, badWheel;
    MmlWheelTelemetry bad;
    void *car;
    MmlVehicleTelemetry last;
};
DriveProbe drive{};
bool stepsOn, contactsOn, ticksOn, crashOn;

void ObserveDrive(const MmlEvent *ev, void *) {
    if (ev->type == MML_EVENT_MISSION_TICK) {
        drive.maxSteps = std::max(drive.maxSteps, drive.inTick);
        drive.inTick = 0;
        return;
    }
    if (ev->type == MML_EVENT_CAR_CRASH) {
        if (ev->actor == drive.car) ++drive.legacy;
        return;
    }
    if (ev->type == MML_EVENT_VEHICLE_CONTACT) {
        ++drive.contacts;
        drive.peakImpact = std::max(drive.peakImpact, ev->crash->speed);
        return;
    }
    const auto &s = *ev->telemetry;
    auto invalid = [&](const char *why, unsigned index = MML_TELEMETRY_WHEELS) {
        if (drive.invalid++) return;
        drive.failure = why;
        drive.badDt = s.dt;
        drive.badStep = drive.steps;
        drive.badWheel = index;
        if (index < MML_TELEMETRY_WHEELS) drive.bad = s.wheels[index];
    };
    if (!ev->actor || s.sequence <= drive.last.sequence || s.dt != ev->dt || !(s.dt > 0) || !(s.mass > 0) ||
        !s.wheel_count || s.wheel_count > MML_TELEMETRY_WHEELS || !s.timestamp_qpc ||
        s.timestamp_qpc < drive.last.timestamp_qpc) {
        invalid("header");
        return;
    }
    drive.last = s;
    drive.car = ev->actor;
    drive.maxDt = std::max(drive.maxDt, s.dt);
    ++drive.steps;
    ++drive.inTick;
    for (unsigned i = 0; i < s.wheel_count; ++i) {
        const auto &wheel = s.wheels[i];
        const auto &c = wheel.contact;
        const auto f = c.tire_force;
        const float force = std::sqrt(f.x*f.x + f.y*f.y + f.z*f.z);
        if (!(c.flags & MML_WHEEL_GROUNDED)) {
            ++drive.airborne;
            if (force != 0 || c.material != -1 || c.suspension_force || c.slip_sine ||
                wheel.longitudinal_limit || wheel.lateral_limit || wheel.slip_valid) invalid("unsupported", i);
            continue;
        }
        ++drive.grounded;
        if ((wheel.input_flags & MML_TIRE_HANDBRAKE) && s.handbrake_force >= 0.001f) {
            ++drive.bypassed;
            if (wheel.slip_valid || c.slip_sine) invalid("handbrake", i);
        } else if (!wheel.slip_valid || !std::isfinite(c.slip_sine)) invalid("slip", i);
        const float normalForce = f.x*c.normal.x + f.y*c.normal.y + f.z*c.normal.z;
        if (!std::isfinite(force) || !(wheel.input_flags & MML_TIRE_GROUNDED) || c.material <= 0)
            invalid("grounded", i);
        if (std::abs(normalForce) > 0.01f * force + 1.f) invalid("normal", i);
        drive.peakForce = std::max(drive.peakForce, force);
    }
}

struct Program {
    int id, callbacks, status;
    void *owner;
    float value;
    bool same;
} script{};
void Result(const MmlScriptResult *r, void *u) {
    auto &s = *static_cast<Program *>(u);
    ++s.callbacks;
    s.status = r->state;
    s.same = r->act_count >= 4 && r->act[3] == s.owner && r->handle == s.id;
    if (r->flt_count > 1) s.value = r->flt[1];
}
int Train(const char *args, MmlReply *reply, void *) {
    auto p = json::parse(args);
    auto *rail = Actor(p, "railway");
    auto *me = H->human_player(M);
    int index = p.at("carriage");
    float speed = 0, m[16]{};
    auto *frame = H->railway_carriage_frame(M, rail, index, &speed);
    MmlRailwayMotionState state{sizeof state};
    if (!me || !frame || !H->frame_world(M, frame, m) || !H->railway_motion_state(M, rail, &state))
        return Reply(reply, {{"valid",false}});
    MmlVec3 centre{m[12],m[13],m[14]}, from{0,.8f,0}, to{0,-.8f,0}, floor{}, normal{};
    int nearest = H->railway_carriage_at(M, rail, &centre);
    int hit = H->railway_cabin_ray(M, rail, index, &from, &to, &floor, &normal);
    int changed = 0, carriage = -1;
    auto op = p.value("operation", "");
    if (op == "board" && hit && nearest == index) {
        MmlVec3 feet{centre.x,centre.y + floor.y + .05f,centre.z};
        if (H->actor_teleport(M, me, &feet, nullptr))
            changed = H->railway_set_passenger(M, me, rail, index);
    }
    if (op == "leave") changed = H->railway_set_passenger(M, me, nullptr, 0);
    auto *riding = H->railway_passenger(M, me, &carriage);
    return Reply(reply, {{"valid",true}, {"frame",reinterpret_cast<uintptr_t>(frame)}, {"nearest",nearest},
        {"speed",speed}, {"drive",state.speed}, {"target",state.target_speed}, {"phase",state.phase},
        {"floor",hit ? Vec(floor) : json(nullptr)}, {"normal",Vec(normal)}, {"changed",changed},
        {"riding",reinterpret_cast<uintptr_t>(riding)}, {"carriage",carriage}});
}

struct MeasureSize {
    float drawn, restored;
    unsigned count;
    bool enabled, pending;
} sizes;

void ObserveSize(const MmlEvent *e, void *) {
    if (!sizes.enabled) return;
    auto *me = H->human_player(M);
    void *model = me ? H->actor_frame(M, me) : nullptr;
    float w[16]{};
    if (!model || !H->frame_world(M, model, w)) return;
    float y = std::sqrt(w[4]*w[4] + w[5]*w[5] + w[6]*w[6]);
    if (e->type == MML_EVENT_RENDER_WORLD) {
        sizes.drawn = y;
        sizes.pending = true;
    } else if (sizes.pending) {
        sizes.restored = y;
        sizes.pending = false;
        ++sizes.count;
    }
}
int Sizes(const char *args, MmlReply *reply, void *) {
    auto p = json::parse(args);
    if (p.value("reset",false)) {
        sizes = {};
        sizes.enabled = true;
    }
    return Reply(reply, {{"drawn",sizes.drawn},{"restored",sizes.restored},{"count",sizes.count}});
}

int ProgramProbe(const char *args, MmlReply *reply, void *) {
    auto p = json::parse(args);
    if (p.value("start", false)) {
        script = {};
        script.owner = H->human_player(M);
        void *act[] = {nullptr, nullptr, nullptr, script.owner};
        float flt[] = {4.25f};
        script.id = H->script_run(M, p.value("hold", false) ? "wait 20000\nend" : "let flt[1] = flt[0] * 2\nwait 50\nend",
                                   script.owner, act, 4, flt, 1, 30000, Result, &script);
    }
    if (p.value("stop", false)) H->script_stop(M, script.id);
    return Reply(reply, {{"id",script.id}, {"state",H->script_state(M,script.id)}, {"calls",script.callbacks},
                         {"result",script.status}, {"value",script.value}, {"same",script.same}});
}

struct SourceCheck {
    float lo[3]{}, hi[3]{};
    bool pending = false, done = false, legacy = false;
    unsigned flags = 0, calls = 0, ordinary = 0, valid = 0, detailed = 0, copies = 0, triangles = 0;
    unsigned billboard = 0, failed = 0, recursive = 0, missing[4]{};
    int ok = 0;
    MmlSceneCollection result{};
} sources;

void ObserveSource(const MmlSceneDraw *draw, void *) {
    auto &s = sources;
    if (!(draw->flags & MML_SCENE_DRAW_COLLECTION)) {
        if (!draw->view) ++s.ordinary;
        return;
    }
    if (!s.calls++) {
        MmlSceneCollection second{sizeof second};
        s.recursive += H->scene_draw_collect(M, s.lo, s.hi, &second);
    }
    if (!s.pending || draw->view || !draw->visual || !draw->stages || draw->kind < 1 || draw->kind > 3) ++s.failed;
    if (draw->kind == 3) {
        MmlSceneBillboard b{sizeof b};
        if (H->scene_draw_billboard(M, draw, &b)) ++s.billboard;
        else ++s.failed;
    }
    MmlSceneGeometry g{sizeof g};
    if (!H->scene_draw_geometry(M, draw, &g)) return;
    if (!g.vertices || !g.vertex || !g.triangles || !g.index || g.vertex_stride != sizeof(MmlSceneVertex) ||
        *std::max_element(g.index, g.index + 3 * g.triangles) >= g.vertices) {
        ++s.failed;
        return;
    }
    ++s.valid;
    if (g.material_detail) ++s.detailed;
    if (g.content_revision) ++s.copies;
    s.triangles += g.triangles;
}

void ReadSources(const MmlEvent *e, void *) {
    auto &s = sources;
    if (!s.pending || !e->world) return;
    s.result.size = sizeof s.result;
    s.ok = s.legacy ? H->scene_draw_collect(M, s.lo, s.hi, &s.result) :
        H->scene_draw_collect_ex(M, s.lo, s.hi, s.flags, &s.result);
    if (s.ok) {
        for (unsigned i = 0; i != s.result.missing_count; ++i) {
            const auto &b = s.result.missing[i];
            if (b.reason < 1 || b.reason > 3 || b.lo[0] > b.hi[0]) ++s.failed;
            else ++s.missing[b.reason];
        }
    }
    s.result.missing = nullptr;
    s.pending = false;
    s.done = true;
}

int Collect(const char *args, MmlReply *reply, void *) {
    const auto p = json::parse(args);
    auto &s = sources;
    const auto caps = H->scene_draw_collect_features(M);
    if (p.value("release", false) && !H->scene_draw_observe(M, nullptr, nullptr)) return 1;
    if (p.contains("center")) {
        s = {};
        float r = p.value("radius", 60.f);
        for (int i = 0; i != 3; ++i) {
            float v = p.at("center").at(i).get<float>();
            s.lo[i] = v - r;
            s.hi[i] = v + r;
        }
        s.legacy = p.value("legacy", false);
        s.flags = p.value("flags", 0u);
        if (!p.value("detached", false) && !H->scene_draw_observe(M, ObserveSource, nullptr)) return 1;
        MmlSceneCollection wrongStage{sizeof wrongStage};
        if (H->scene_draw_collect(M, s.lo, s.hi, &wrongStage)) return 1;
        s.pending = true;
    }
    return Reply(reply, {{"caps",caps},{"done",s.done},{"ok",s.ok},{"frame",s.result.frame},
        {"visited",s.result.visited},{"selected",s.result.selected},{"draws",s.result.draws},
        {"callbacks",s.calls},{"ordinary",s.ordinary},{"valid",s.valid},{"triangles",s.triangles},
        {"details",s.detailed},{"revisions",s.copies},{"billboards",s.billboard},{"missing",s.missing},
        {"bad",s.failed},{"recursive",s.recursive}});
}

int Skins(const char *args, MmlReply *reply, void *) {
    const auto p = json::parse(args);
    json result;
    if (p.contains("gpu"))
        result["gpu"] = H->skin_gpu(M, p.at("gpu").get<bool>() ? 1 : 0);
    if (p.contains("model")) {
        const auto model = p.at("model").get<std::string>();
        const auto mesh = p.value("mesh", "");
        MmlSkinMesh src{};
        if (!H->skin_get(M, model.c_str(), mesh.empty() ? nullptr : mesh.c_str(), 0, &src))
            return Reply(reply, {{"found", false}});
        MmlSkinLod lod = src.skin;
        constexpr unsigned k = MML_SKIN_INFLUENCES;
        auto n = lod.vertices;
        if (!n || !lod.bones || !lod.bone || !lod.count || !lod.index || !lod.weight) return 1;
        std::vector<uint8_t> counts(lod.count, lod.count + n);
        std::vector<uint16_t> indices(lod.index, lod.index + n*k);
        std::vector<float> weights(lod.weight, lod.weight + n*k);
        if (p.value("eight", false)) {
            for (unsigned i = 0; i != n; ++i) {
                unsigned size = counts[i];
                if (!size) continue;
                if (size > 2) return 1;
                for (unsigned j = 0; j != k; ++j) {
                    indices[i*k+j] = lod.index[i*k+(j % size)];
                    weights[i*k+j] = lod.weight[i*k+(j % size)] * (float(size) / k);
                }
                counts[i] = k;
            }
        }
        if (p.value("bad", false)) counts[0] = 1, indices[0] = 0xffff;
        lod.count = counts.data();
        lod.index = indices.data();
        lod.weight = weights.data();
        char error[256]{};
        const bool remove = p.value("release", false);
        result["ok"] = H->skin_set(M, model.c_str(), src.mesh, remove ? nullptr : &lod,
                                    remove ? 0 : 1, error, sizeof error);
        result["error"] = error;
        result["mesh"] = src.mesh;
        result["vertices"] = n;
        result["bones"] = lod.bones;
        result["found"] = true;
    }
    return Reply(reply, result);
}

int Textures(const char *args, MmlReply *reply, void *) {
    const auto p = json::parse(args);
    int rc = 1;
    if (p.contains("prefetch")) {
        MmlTexturePrefetchSettings opt{sizeof opt,0,p.at("prefetch").get<unsigned>(),p.value("radius", 800.f)};
        if (p.contains("center")) {
            opt.flags = MML_TEXTURE_PREFETCH_CENTER;
            for (unsigned i = 0; i != 3; ++i) opt.center[i] = p.at("center").at(i).get<float>();
        }
        rc = H->scene_texture_prefetch(M, &opt);
    }
    if (p.contains("audit")) {
        MmlTextureAuditSettings opt{sizeof opt, 8u << 20, 40, 35, p.value("radius", 50.f), p.at("audit").get<unsigned>()};
        rc = H->scene_texture_audit(M, &opt);
    }
    if (p.value("release", false)) rc = H->scene_texture_prefetch(M, nullptr);
    if (p.value("end", false)) rc = H->scene_texture_audit(M, nullptr);
    MmlTexturePrefetchState state{sizeof state}, truncated{4};
    const int active = H->scene_texture_prefetch_state(M, &state);
    if (H->scene_texture_prefetch_state(M, &truncated) || truncated.size != 4) return 1;
    unsigned events[8]{};
    uint64_t dropped = 0;
    if (p.value("read", false)) {
        MmlTextureAuditEvent batch[128]{};
        auto n = H->scene_texture_audit_read(M, batch, 128, &dropped);
        if (n > 128) return 1;
        for (unsigned i = 0; i != n; ++i) {
            const auto &e = batch[i];
            if (!e.qpc || !e.kind || e.kind >= 8 ||
                (e.kind != MML_TEXTURE_AUDIT_RESET && !e.texture)) return 1;
            ++events[e.kind];
        }
    }
    return Reply(reply, {{"rc",rc},{"features",H->scene_texture_audit_features(M)},{"active",active},
        {"blocks",state.active_blocks},{"indexed",state.indexed_blocks},{"scanned",state.scanned_blocks},
        {"textures",state.textures},{"bytes",state.indexed_bytes},{"ready",state.ready},{"pending",state.pending},
        {"native",state.native_only},{"ahead",state.native_ready},{"submitted",state.submitted_bytes},
        {"submits",state.submits},{"events",events},{"dropped",dropped}});
}

int City(const char *args, MmlReply *reply, void *) {
    const auto p = json::parse(args);
    int rc = 1;
    if (p.contains("radius")) rc = H->scene_residency_camera(M, p.at("radius").get<float>());
    if (p.contains("lo") && p.contains("hi")) {
        float lo[3], hi[3];
        for (unsigned i = 0; i < 3; ++i) {
            lo[i] = p.at("lo").at(i).get<float>();
            hi[i] = p.at("hi").at(i).get<float>();
        }
        rc = H->scene_residency(M, lo, hi);
    }
    if (p.value("release", false)) rc = H->scene_residency(M, nullptr, nullptr);
    MmlSceneResidencyState s{sizeof s}, bad{4};
    if (!H->scene_residency_state(M, &s) || H->scene_residency_state(M, &bad) || bad.size != 4) return 1;
    return Reply(reply, {{"rc",rc}, {"requested",s.requested}, {"ready",s.ready}, {"owners",s.owners},
        {"blocks",s.blocks}, {"active",s.active}, {"required",s.required}, {"available",s.available},
        {"generation",s.scene_generation}, {"lo",{s.lo[0],s.lo[1],s.lo[2]}}, {"hi",{s.hi[0],s.hi[1],s.hi[2]}}});
}

int Telemetry(const char *args, MmlReply *reply, void *) {
    if (!MML_HAS(H, vehicle_contact_threshold)) return 1;
    const bool ffbAvailable = MML_HAS(H, ffb_state) && MML_HAS(H, ffb_device) && MML_HAS(H, ffb_mute);
    const auto p = json::parse(args);
    if (p.value("start", false)) {
        if (!stepsOn) stepsOn = H->subscribe(M, MML_EVENT_VEHICLE_PHYSICS_STEP, ObserveDrive, nullptr);
        if (!contactsOn) contactsOn = H->subscribe(M, MML_EVENT_VEHICLE_CONTACT, ObserveDrive, nullptr);
        if (!ticksOn) ticksOn = H->subscribe(M, MML_EVENT_MISSION_TICK, ObserveDrive, nullptr);
        if (!crashOn) crashOn = H->subscribe(M, MML_EVENT_CAR_CRASH, ObserveDrive, nullptr);
    }
    if (p.value("reset", false)) drive = {};
    if (p.contains("mute") && (!ffbAvailable || !H->ffb_mute(M, p.at("mute").get<bool>()))) return 1;
    if (p.contains("threshold") && !H->vehicle_contact_threshold(M, p.at("threshold").get<float>())) return 1;
    MmlFfbState ffb{sizeof ffb};
    MmlFfbDevice device{sizeof device};
    if (ffbAvailable && !H->ffb_state(M, &ffb)) return 1;
    const bool deviceFound = ffbAvailable && p.contains("device") && H->ffb_device(M, p.at("device").get<int>(), &device);
    MmlFfbState shortState{4};
    MmlFfbDevice shortDevice{4};
    const bool bounded = !ffbAvailable || (!H->ffb_state(M, &shortState) && !H->ffb_device(M, 0, &shortDevice) &&
        shortState.size == 4 && shortDevice.size == 4);
    const bool rejects = !H->vehicle_contact_threshold(M, -1) &&
        !H->vehicle_contact_threshold(M, std::numeric_limits<float>::quiet_NaN()) && (!ffbAvailable || !H->ffb_device(M, -1, &device));
    json wheels = json::array();
    for (unsigned i = 0; i < drive.last.wheel_count; ++i) {
        const auto &w = drive.last.wheels[i];
        wheels.push_back({{"mount",Vec(w.mount)}, {"flags",w.flags}, {"radius",w.radius},
                          {"material",w.contact.material}, {"load",w.contact.suspension_force}});
    }
    json failure;
    if (drive.failure) {
        const auto &w = drive.bad;
        failure = {{"why",drive.failure},{"step",drive.badStep},{"dt",drive.badDt},{"wheel",drive.badWheel},
                   {"flags",w.input_flags},{"material",w.contact.material},{"normal",Vec(w.contact.normal)},
                   {"force",Vec(w.contact.tire_force)},{"velocity",Vec(w.contact.velocity)},
                   {"rolling",Vec(w.contact.rolling)},{"load",w.contact.suspension_force},{"slip",w.contact.slip_sine}};
    }
    return Reply(reply, {{"subscribed",stepsOn && contactsOn && ticksOn && crashOn}, {"rejects",rejects},
        {"failure",failure},
        {"steps",drive.steps}, {"max_steps",drive.maxSteps}, {"max_dt",drive.maxDt}, {"invalid",drive.invalid},
        {"peak_force",drive.peakForce}, {"grounded",drive.grounded}, {"airborne",drive.airborne},
        {"contacts",drive.contacts}, {"impact",drive.peakImpact}, {"wheels",wheels},
        {"bypassed",drive.bypassed}, {"legacy",drive.legacy},
        {"mass",drive.last.mass}, {"gear",drive.last.effective_gear}, {"ratio",drive.last.ratio},
        {"ffb",ffbAvailable}, {"owned",ffb.owned}, {"muted",ffb.muted}, {"driver",ffb.driver_present},
        {"has_car",ffb.has_car}, {"vehicle_enabled",ffb.vehicle_enabled}, {"direct",ffb.direct_steering},
        {"created",ffb.created}, {"active",ffb.active}, {"blocked",ffb.blocked_starts}, {"bounds",bounded},
        {"bindings",{ffb.steering_device[0], ffb.steering_device[1]}}, {"device",deviceFound},
        {"capable",device.capable}, {"effects",device.effects}, {"acquire",device.acquire_requested}});
}

int observer;
unsigned seenUi, seenMotion, lastUi, framesSeen;
bool sampleMotion;
unsigned motionSamples, movingPixels, invalidPixels;
void InspectMotion(const MmlGfxFrame *frame) {
    auto *srv = static_cast<ID3D11ShaderResourceView *>(frame->motion);
    auto *dev = static_cast<ID3D11Device *>(frame->device);
    auto *ctx = static_cast<ID3D11DeviceContext *>(frame->context);
    ID3D11Resource *src = nullptr;
    srv->GetResource(&src);
    if (!src) return;
    ID3D11Texture2D *texture = nullptr;
    src->QueryInterface(IID_PPV_ARGS(&texture));
    src->Release();
    if (!texture) return;
    D3D11_TEXTURE2D_DESC td{};
    texture->GetDesc(&td);
    if (td.Format == DXGI_FORMAT_R16G16_FLOAT && td.Width >= 16 && td.Height >= 16) {
        const D3D11_BOX box{td.Width/4, td.Height/4, 0, td.Width*3/4, td.Height*3/4, 1};
        td.Width = box.right - box.left;
        td.Height = box.bottom - box.top;
        td.Usage = D3D11_USAGE_STAGING;
        td.BindFlags = td.MiscFlags = 0;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ID3D11Texture2D *copy = nullptr;
        if (SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &copy))) {
            ctx->CopySubresourceRegion(copy, 0, 0, 0, 0, texture, 0, &box);
            D3D11_MAPPED_SUBRESOURCE map{};
            if (SUCCEEDED(ctx->Map(copy, 0, D3D11_MAP_READ, 0, &map))) {
                movingPixels = invalidPixels = 0;
                for (unsigned y = 0; y < td.Height; ++y) {
                    const auto *v = reinterpret_cast<const uint16_t *>(
                        static_cast<const unsigned char *>(map.pData) + y * map.RowPitch);
                    for (unsigned x = 0; x < td.Width; ++x) {
                        // Positive half-floats are ordered as unsigned shorts.
                        const int largest = std::max(v[2*x] & 0x7fff, v[2*x+1] & 0x7fff);
                        if (largest >= 0x7c00) ++invalidPixels;
                        else if (largest > 0x3000) ++movingPixels; // 1/8 pixel
                    }
                }
                ++motionSamples;
                ctx->Unmap(copy, 0);
            }
            copy->Release();
        }
    }
    texture->Release();
}
void ObserveLayers(const MmlGfxFrame *frame, void *) {
    ++framesSeen;
    if (MML_GFX_HAS(frame, ui_frames) && frame->ui) {
        ++seenUi;
        lastUi = frame->ui_frames;
    }
    if (MML_GFX_HAS(frame, motion) && frame->motion) {
        ++seenMotion;
        if (sampleMotion) {
            sampleMotion = false;
            InspectMotion(frame);
        }
    }
}
int Layers(const char *args, MmlReply *reply, void *) {
    auto p = json::parse(args);
    if (p.value("sample", false)) sampleMotion = true;
    if (!observer) observer = H->gfx_pass(M, 510, ObserveLayers, nullptr);
    if (p.contains("ui")) H->gfx_ui(M, p.at("ui").get<int>());
    if (p.contains("motion") && MML_HAS(H, gfx_motion)) H->gfx_motion(M, p.at("motion").get<bool>());
    return Reply(reply, {{"observer", observer}, {"frames", framesSeen}, {"ui", seenUi},
                         {"last_ui", lastUi}, {"motion", seenMotion}, {"samples", motionSamples},
                         {"moving", movingPixels}, {"invalid", invalidPixels}});
}
int Wire(const char *args, MmlReply *reply, void *) {
    auto p = json::parse(args);
    return Reply(reply, {{"ok", H->scene_wireframe(M, p.value("enabled", false)) != 0}});
}
int Grip(const char *args, MmlReply *reply, void *) {
    const auto p = json::parse(args);
    MmlRagdollGrip sample{};
    sample.size = sizeof sample;
    sample.op = static_cast<MmlRagdollGripOp>(p.value("op", 1));
    sample.handle = p.value("handle", 0u);
    sample.actor = Actor(p,"actor");
    if (p.contains("from")) sample.from = Vec(p["from"]);
    if (p.contains("to")) sample.to = Vec(p["to"]);
    if (p.contains("target")) sample.target = Vec(p["target"]);
    MmlVec3 speed{};
    if (p.contains("velocity")) { speed = Vec(p["velocity"]); sample.release_velocity = &speed; }
    if (!H->ragdoll_grip(M,&sample)) return Reply(reply, {{"ok",false}});
    if (sample.op == MML_RAGDOLL_MOVE && p.contains("frames")) {
        tracked = sample;
        tracked.release_velocity = nullptr;
        trackedFrames = p["frames"];
    }
    return Reply(reply, {{"ok",true},{"handle",sample.handle},{"part",sample.part},{"fraction",sample.fraction},
                         {"point",Vec(sample.point)},{"normal",Vec(sample.normal)},{"velocity",Vec(sample.velocity)},
                         {"touching",sample.touching},{"contact_normal",Vec(sample.contact_normal)}});
}
int Fault(const char *, MmlReply *, void *) {
    *static_cast<volatile int *>(nullptr) = 1;
    return 0;
}
struct SupportTest {
    void *car;
    unsigned mask, calls, all;
} tyres;
uint32_t MeasuredSupport(void *car, void *u) {
    if (u != &tyres || !car) return 0;
    ++tyres.all;
    if (car != tyres.car) return 0;
    ++tyres.calls;
    return tyres.mask;
}
int CorpseProbe(const char *args, MmlReply *reply, void *) {
    auto params = json::parse(args);
    MmlVec3 p = Vec(params.at("at"));
    void *list[128]{};
    int n = H->actors_list(M, MML_ACTOR_HUMAN, list, 128);
    for (int i = 0; i < std::min(n,128); ++i) {
        MmlActorState state{sizeof state};
        if (!H->actor_state(M, list[i], &state) || std::abs(state.local_position.x-p.x) > .3f ||
            std::abs(state.local_position.y-p.y) > .3f || std::abs(state.local_position.z-p.z) > .3f) continue;
        const int rejected = H->human_corpse_collision(M, H->human_player(M), 1);
        int rc = H->human_corpse_collision(M, list[i], params.at("suppress").get<bool>());
        return Reply(reply, {{"rc",rc},{"found",true},{"alive",state.alive},{"player",rejected}});
    }
    return Reply(reply, {{"found",false},{"count",n}});
}

int SupportProbe(const char *args, MmlReply *reply, void *) {
    auto p = json::parse(args);
    int rc = -1;
    if (p.contains("mask")) {
        tyres.car = H->player_car(M);
        tyres.mask = p.at("mask").get<unsigned>();
        rc = H->vehicle_support_hook(M,MeasuredSupport,&tyres);
    }
    if (p.value("remove",false)) rc = H->vehicle_support_hook(M,nullptr,nullptr);
    void *car = H->player_car(M);
    unsigned ground = 0, detached = 0, count = 0;
    for (; car && count < 32; ++count) {
        MmlWheelContact w{sizeof w};
        if (!H->car_wheel_contact(M,car,count,&w)) break;
        if (w.flags & MML_WHEEL_GROUNDED) ground |= 1u << count;
        if (w.flags & MML_WHEEL_DETACHED) detached |= 1u << count;
    }
    return Reply(reply, {{"rc",rc},{"mask",tyres.mask},{"calls",tyres.calls},{"all",tyres.all},
                         {"ground",ground},{"detached",detached},{"count",count}});
}

struct DogTest {
    int ai, hits, errors, count;
    float before, after;
    bool paused;
    void *dog;
} pack;
int DogThink(const MmlDogState *state, uint32_t, void *user) {
    if (user != &pack || !state || state->size < sizeof *state || !state->actor || !state->model) {
        ++pack.errors;
        return 0;
    }
    if (state->actor != pack.dog) return 0;
    ++pack.ai;
    return pack.paused;
}
void DogNote(const MmlEvent *e, void *user) {
    if (e->actor != pack.dog) return;
    auto *hit = e->dog_hit;
    MmlDogState now{sizeof now};
    if (user != &pack || !hit || hit->size < sizeof *hit || !hit->has_ray || hit->type ||
        hit->attacker != H->human_player(M) || !H->dog_state(M, e->actor, &now) ||
        hit->model != now.model || hit->health_after != now.health ||
        std::abs(hit->health_before-hit->damage-now.health) > .001f ||
        hit->direction.z != 1.f || !std::isfinite(hit->origin.y)) {
        ++pack.errors;
        return;
    }
    ++pack.hits;
    pack.before = hit->health_before;
    pack.after = hit->health_after;
}
int DogProbe(const char *args, MmlReply *reply, void *) {
    auto p = json::parse(args);
    json r;
    if (!pack.dog) {
        void *list[32]{};
        int n = H->actors_list(M, MML_ACTOR_DOG, list, 32);
        for (int i = 0; i < std::min(n,32); ++i) {
            MmlDogState state{sizeof state};
            if (H->dog_state(M,list[i],&state) && state.health > 0 && state.model &&
                state.volumes[0] && state.volumes[1] && (state.flags & MML_DOG_MODEL_VISIBLE)) {
                if (!pack.dog) pack.dog = list[i];
                ++pack.count;
            }
        }
        if (!pack.dog) return Reply(reply, {{"count",0},{"total",n}});
        pack.paused = true;
        if (!H->subscribe(M,MML_EVENT_DOG_HIT,DogNote,&pack) || !H->dog_ai_filter(M,DogThink,&pack))
            ++pack.errors;
    }
    auto *dog = pack.dog;
    MmlDogState s{sizeof s}, tinyPrefix{sizeof(uint32_t),0xfeed};
    if (!H->dog_state(M,dog,&s)) return Reply(reply, {{"missing",true}});
    void *player = H->human_player(M);
    MmlVec3 pos = s.local_pos, facing = s.local_facing;
    if (p.value("check",false)) {
        MmlVec3 scaled{.3f,.6f,.4f};
        MmlVec3 bad{std::numeric_limits<float>::quiet_NaN(),0,1};
        MmlDogState test{sizeof test};
        bool rejected = !H->dog_state(M,dog,&tinyPrefix) && tinyPrefix.flags == 0xfeed &&
            !H->dog_state(M,player,&test) && !H->dog_place(M,dog,&bad,&scaled) &&
            !H->dog_resume(M,player) && !H->dog_bullet_hit(M,dog,&pos,&scaled,-1,player) &&
            !H->blood_impact(M,&bad,&scaled,.1f) && !H->blood_impact(M,&pos,&scaled,0);
        pos.x += .05f;
        bool placed = H->dog_place(M,dog,&pos,&scaled) && H->dog_state(M,dog,&test) &&
            std::abs(test.local_pos.x-pos.x) < .001f && std::abs(test.local_facing.x-.6f) < .001f &&
            std::abs(test.local_facing.y) < .001f && std::abs(test.local_facing.z-.8f) < .001f &&
            H->dog_place(M,dog,&s.local_pos,&facing);
        r["rejected"] = rejected;
        r["placed"] = placed;
        r["blood"] = H->blood_impact(M,&s.local_pos,&scaled,.1f);
    }
    if (p.contains("pause")) pack.paused = p.at("pause").get<bool>();
    if (p.contains("amount")) {
        MmlVec3 direction{0,0,1};
        pos.y += .5f;
        r["hit"] = H->dog_bullet_hit(M,dog,&pos,&direction,p.at("amount").get<float>(),player);
    }
    if (p.value("resume",false)) r["resumed"] = H->dog_resume(M,dog);
    if (p.value("remove",false)) r["removed"] = H->dog_ai_filter(M,nullptr,nullptr);
    if (!H->dog_state(M,dog,&s)) ++pack.errors;
    r.update({{"count",pack.count},{"steps",pack.ai},{"errors",pack.errors},{"hits",pack.hits},
              {"before",pack.before},{"after",pack.after},{"health",s.health},{"flags",s.flags}});
    return Reply(reply, r);
}

struct BulletTest {
    int mode, casts, offered, impacts, ignored, exclusions, body, filters, errors, redirected;
    void *person, *player;
    bool subscribed;
} salvo;

int TestRay(const MmlProjectileSegment *segment, MmlProjectileHit *hit, void *user) {
    if (user != &salvo || !segment || !hit || segment->size < sizeof *segment ||
        !(segment->limit > 0) || hit->distance != segment->limit) {
        ++salvo.errors;
        return 0;
    }
    ++salvo.casts;
    if (segment->shooter != salvo.player) return 0;
    hit->distance = segment->limit * .4f;
    hit->object = 0xfedcba98u;
    hit->part = 17;
    hit->kind = 78;
    ++salvo.offered;
    return 1;
}
int ReceiveRay(const MmlProjectileSegment *segment, const MmlProjectileHit *hit, void *user) {
    if (user != &salvo || !segment || !hit || segment->shooter != salvo.player ||
        hit->object != 0xfedcba98u || hit->part != 17 || hit->kind != 78 ||
        std::abs(hit->distance - segment->limit * .4f) > .0001f) { ++salvo.errors; return 0; }
    ++salvo.impacts;
    if (salvo.mode != 2) { ++salvo.ignored; return 0; }
    MmlHumanHit contact{};
    auto copy = *segment;
    if (H->projectile_human_hit(M, &copy, salvo.person, 17, &contact) != -1 ||
        H->projectile_human_hit(M, segment, salvo.player, 17, &contact) != -1 ||
        H->projectile_human_hit(M, segment, salvo.person, 17, &contact) != 1 ||
        !contact.taken || contact.attacker != salvo.player || contact.shape != 17 ||
        std::abs(contact.pos.x - (segment->from.x + segment->direction.x * hit->distance)) > .0001f ||
        H->projectile_human_hit(M, segment, salvo.person, 17, &contact) != -1) ++salvo.errors;
    else ++salvo.redirected;
    return 1;
}
int ExcludeRays(void **out, int room, void *user) {
    if (user != &salvo || !out || room <= 0) { ++salvo.errors; return 0; }
    ++salvo.exclusions;
    // The target's own volume is far outside the flight path. Return
    // both a real moving-object handle and its duplicate.
    MmlActorState state{sizeof state};
    if (!H->actor_state(M,salvo.person,&state)) { ++salvo.errors; return 0; }
    const auto &p = state.local_position;
    float lo[]{p.x-2,p.y-2,p.z-2}, hi[]{p.x+2,p.y+2,p.z+2};
    MmlShape shapes[16]{};
    int n = H->world_shapes(M,lo,hi,MML_WORLD_MOVING,shapes,16);
    for (int i = 0; i < std::min(n,16); ++i) {
        if (shapes[i].actor != salvo.person || !shapes[i].prim) continue;
        out[0] = const_cast<void *>(shapes[i].prim);
        if (room > 1) out[1] = out[0];
        return std::min(2,room);
    }
    ++salvo.errors;
    return 0;
}
int FilterRay(void *person, int walker, MmlHumanHit *hit, void *user) {
    if (person != salvo.person) return MML_HIT_GAME;
    ++salvo.filters;
    if (walker || user != &salvo || !hit || hit->shape != 2 || hit->attacker != salvo.player) ++salvo.errors;
    return MML_HIT_TAKEN;
}
void NoteRay(const MmlEvent *e, void *user) {
    if (e->actor != salvo.person) return;
    if (!e->hit || !e->hit->taken || user != &salvo || e->hit->attacker != salvo.player ||
        e->hit->shape != (salvo.mode == 2 ? 17 : 2)) ++salvo.errors;
    ++salvo.body;
}
int BallisticProbe(const char *args, MmlReply *reply, void *) {
    auto params = json::parse(args);
    int rc = -1;
    if (params.contains("mode")) {
        int mode = params.at("mode");
        if (!salvo.person) {
            void *list[128]{};
            const auto at = Vec(params.at("at"));
            int n = H->actors_list(M,MML_ACTOR_HUMAN,list,128);
            for (int i = 0; i < std::min(n,128); ++i) {
                MmlActorState s{sizeof s};
                if (H->actor_state(M,list[i],&s) && !s.alive &&
                    std::abs(s.local_position.x-at.x) < .3f && std::abs(s.local_position.z-at.z) < .3f)
                    salvo.person = list[i];
            }
            salvo.player = H->human_player(M);
        }
        if (!salvo.person) return Reply(reply, {{"rc",0},{"missing",true}});
        if (!salvo.subscribed) {
            salvo.subscribed = H->subscribe(M,MML_EVENT_HUMAN_HIT,NoteRay,&salvo) &&
                               H->hit_filter(M,FilterRay,&salvo);
            if (!salvo.subscribed) ++salvo.errors;
        }
        MmlProjectileProvider provider{sizeof provider, TestRay, ReceiveRay, ExcludeRays};
        MmlProjectileProvider bad{sizeof provider, TestRay, nullptr, nullptr};
        if (H->projectile_trace(M,&bad,&salvo)) ++salvo.errors;
        salvo.mode = mode;
        if (mode == 3) {
            const auto p = Vec(params.at("centre"));
            MmlCapsule caps[2]{{{p.x,p.y,p.z+9},{p.x,p.y+3,p.z+9},.5f},
                               {{p.x,p.y-1,p.z},{p.x,p.y+3,p.z},.8f}};
            rc = H->projectile_trace(M,nullptr,nullptr) && H->bullet_shape(M,salvo.person,caps,2);
            caps[1].radius = -1;
            if (H->bullet_shape(M,salvo.person,caps,2)) ++salvo.errors;
        } else {
            rc = H->bullet_shape(M,salvo.person,nullptr,mode == 2 ? MML_BULLET_EXTERNAL_SHAPE : 0) &&
                 H->projectile_trace(M,mode ? &provider : nullptr,&salvo);
        }
        MmlHumanHit outside{};
        MmlProjectileSegment segment{sizeof segment};
        if (H->projectile_human_hit(M,&segment,salvo.person,17,&outside) != -1) ++salvo.errors;
    }
    return Reply(reply, {{"rc",rc},{"mode",salvo.mode},{"casts",salvo.casts},{"offered",salvo.offered},
        {"impacts",salvo.impacts},{"body",salvo.body},{"errors",salvo.errors},{"redirected",salvo.redirected},
        {"exclusions",salvo.exclusions},{"filters",salvo.filters},{"ignored",salvo.ignored}});
}

struct RiderTest {
    int active, hits, cars, trains, drivers, deaths, clones, paired, failures;
    int rays, taxiRays, surfaces;
    unsigned last, victim;
    void *model, *target;
    MmlTransportOccupant occupant;
} rides;
void RiderNotice(const MmlEvent *e, void *) {
    if (e->type == MML_EVENT_BULLET_HIT) {
        const auto *b = e->bullet;
        if (!b || b->shooter != e->actor || !std::isfinite(b->damage) || !std::isfinite(b->pos.y) ||
            !std::isfinite(b->normal.z) || !std::isfinite(b->dir.x) ||
            std::abs(b->dir.x*b->dir.x + b->dir.y*b->dir.y + b->dir.z*b->dir.z - 1.f) > .005f ||
            (b->actor && !b->prim)) { ++rides.failures; return; }
        ++rides.rays;
        if (!b->actor) ++rides.surfaces;
        if (b->actor && b->actor == rides.target && b->shooter == H->human_player(M)) ++rides.taxiRays;
        return;
    }
    if (e->type == MML_EVENT_TRANSPORT_SHOT) {
        const auto *s = e->transport_shot;
        if (!s || s->size < sizeof *s || !s->id || rides.last == s->id || !s->carrier ||
            !(s->damage > 0) || !std::isfinite(s->origin.x) || !std::isfinite(s->direction.z)) {
            ++rides.failures;
            return;
        }
        ++rides.hits;
        rides.last = s->id;
        if (s->kind == MML_TRANSPORT_ROAD && s->carrier == rides.target) ++rides.cars;
        if (s->kind == MML_TRANSPORT_RAIL) ++rides.trains;
        if (s->occupant_model) {
            if (s->id == rides.victim && s->occupant_model == rides.model) ++rides.paired;
            else ++rides.failures;
        }
        return;
    }
    const auto *o = e->transport_occupant;
    if (!o || o->size < sizeof *o || !o->model || !o->carrier || !o->identity ||
        !(o->flags & MML_TRANSPORT_OCCUPANT_PRESENT)) { ++rides.failures; return; }
    rides.occupant = *o;
    auto old = *o;
    old.size = offsetof(MmlTransportOccupant, shot_id);
    if (H->transport_occupant_flags(M, o) != o->flags || H->transport_occupant_flags(M, &old) != o->flags)
        ++rides.failures;
    old.identity = o->carrier;
    if (H->transport_occupant_flags(M, &old)) ++rides.failures;
    if (o->flags & MML_TRANSPORT_OCCUPANT_DRIVER) ++rides.drivers;
    if (e->type == MML_EVENT_TRANSPORT_OCCUPANT_KILL) {
        ++rides.deaths;
        rides.victim = o->shot_id;
        rides.model = o->model;
    } else {
        if (!o->clone || o->clone == o->model || o->kind != MML_TRANSPORT_ROAD) ++rides.failures;
        ++rides.clones;
    }
}
int RiderProbe(const char *args, MmlReply *reply, void *) {
    auto params = json::parse(args);
    if (params.contains("at") && MML_HAS(H, world_near) && MML_HAS(H, road_car_flags) &&
        MML_HAS(H, actor_frame) && MML_HAS(H, frame_find_child) && MML_HAS(H, frame_world)) {
        MmlVec3 p = Vec(params.at("at"));
        const float at[] = {p.x, p.y, p.z};
        void *car = nullptr;
        if (H->world_near(M, at, .5f, MML_ACTOR_CAR, &car, 1) != 1 ||
            H->road_car_flags(M, car) != (MML_ROAD_CAR | MML_ROAD_TRAFFIC)) return Reply(reply, {{"driver",false}});
        void *root = H->actor_frame(M, car);
        void *model = root ? H->frame_find_child(M, root, "trf_car_driver") : nullptr;
        void *node = model ? H->frame_find_child(M, model, "neck") : nullptr;
        float seat[16]{}, joint[16]{};
        if (!node || !H->frame_world(M, node, joint) || !H->frame_world(M, model, seat)) return Reply(reply, {{"driver",false}});
        if (params.value("pull",false) && MML_HAS(H, car_pull_occupant)) {
            auto *player = H->human_player(M);
            bool wrong = H->car_pull_occupant(M, player, car, 1) != 0;
            bool pulled = H->car_pull_occupant(M, player, car, 0) != 0;
            return Reply(reply, {{"pulled",pulled},{"wrong",wrong},{"clones",rides.clones}});
        }
        return Reply(reply, {{"driver",true},{"seat",{seat[12],seat[13],seat[14]}},
                             {"neck",{joint[12],joint[13],joint[14]}}});
    }
    if (!rides.active) {
        rides.target = H->road_seat_of(M, H->human_player(M), nullptr);
        rides.active = H->subscribe(M,MML_EVENT_BULLET_HIT,RiderNotice,nullptr) &&
            H->subscribe(M,MML_EVENT_TRANSPORT_SHOT,RiderNotice,nullptr) &&
            H->subscribe(M,MML_EVENT_TRAFFIC_DRIVER_CLONE,RiderNotice,nullptr) &&
            H->subscribe(M,MML_EVENT_TRANSPORT_OCCUPANT_KILL,RiderNotice,nullptr) ? 1 : -1;
    }
    auto now = rides.occupant.size ? H->transport_occupant_flags(M, &rides.occupant) : 0;
    return Reply(reply, {{"active",rides.active},{"taxi",rides.target != nullptr},{"hits",rides.hits},
        {"rays",rides.rays},{"taxi_rays",rides.taxiRays},{"static",rides.surfaces},
        {"cars",rides.cars},{"rail",rides.trains},{"drivers",rides.drivers},{"deaths",rides.deaths},
        {"clones",rides.clones},{"paired",rides.paired},{"failures",rides.failures},{"last",rides.last},{"flags",now}});
}
struct EntryTest {
    void *car = nullptr;
    int seen[6]{}, cancelled = 0, reserved = 0, failures = 0, mode = 0;
} door;
int EntryHook(const MmlCarInteraction *event, void *data) {
    if (data != &door || !event || event->size < sizeof *event || event->phase < 1 || event->phase > 5 ||
        event->human != H->human_player(M)) { ++door.failures; return 0; }
    ++door.seen[event->phase];
    if (event->phase == MML_CAR_EXIT_FINISH) return 1; // advisory
    if (event->car != door.car || event->seat < 0) { ++door.failures; return 0; }
    if (event->phase == MML_CAR_ENTRY_FINISH) {
        if (H->car_entry_reserved(M, event->human, event->car, event->seat)) ++door.reserved;
        if (door.mode == 2) {
            if (H->car_entry_cancel(M, event->human, event->car, event->seat)) ++door.cancelled;
            return 1;
        }
    }
    return (event->phase == MML_CAR_ENTRY_RESOLVED && door.mode == 1) ||
           (event->phase == MML_CAR_SEAT_CHANGE && door.mode == 3) ||
           (event->phase == MML_CAR_DRIVE_FROM_PASSENGER && door.mode == 4);
}
int EntryProbe(const char *args, MmlReply *reply, void *) {
    auto p = json::parse(args);
    const auto op = p.value("op", "status");
    auto *human = H->human_player(M);
    int current = -1;
    auto *car = H->road_seat_of(M, human, &current);
    int rc = 1;
    const int seat = p.value("seat", 0);
    if (op == "install") {
        door = {};
        door.car = car;
        rc = car && H->car_interaction_hook(M, EntryHook, &door);
    }
    if (!door.car) return Reply(reply, {{"rc",0}});
    if (!car && current != -1) ++door.failures;
    if (H->railway_passenger && H->railway_carriage_frame) {
        int carriage = -73;
        float speed = -35.25f;
        if (H->railway_passenger(M, human, &carriage) || carriage != -73 ||
            H->railway_carriage_frame(M, door.car, 0, &speed) || speed != -35.25f) ++door.failures;
    }
    if (p.contains("mode")) door.mode = p["mode"];
    const bool can = H->car_entry_can(M, human, door.car, seat) != 0;
    if (op == "resume") rc = H->car_entry_resume(M, human, door.car, seat, p.value("alt", 0));
    if (op == "pull") rc = H->car_pull_occupant(M, human, door.car, seat);
    if (op == "cancel") rc = H->car_entry_cancel(M, human, door.car, seat);
    if (op == "remove") rc = H->car_interaction_hook(M, nullptr, nullptr);
    MmlRoadSeat slots[MML_ROAD_MAX_SEATS]{};
    int count = H->road_seats(M, door.car, slots, MML_ROAD_MAX_SEATS);
    return Reply(reply, {{"rc",rc},{"can",can},{"seat",current},{"same",car == door.car},
        {"busy",seat >= 0 && seat < count && seat < MML_ROAD_MAX_SEATS && slots[seat].owner != nullptr},
        {"pending",H->car_entry_reserved(M,human,door.car,seat)},{"calls",door.seen},
        {"failures",door.failures},{"reserved",door.reserved},{"cancelled",door.cancelled}});
}
struct GearboxProbeState {
    MmlGearboxControl control;
    unsigned calls, elapsed, selected, engaged, failures;
    bool pass;
} gearbox;

int Transmission(void *car, uint32_t ms, const MmlGearboxState *s, MmlGearboxControl *control, void *user) {
    ++gearbox.calls;
    if (user != &gearbox || !s || s->size != sizeof *s || s->drive.size != sizeof s->drive ||
        !control || control->size != sizeof *control || control->flags || !car ||
        s->drive.gear_max < 1 || s->drive.gear < -1 || s->drive.gear >= 31 ||
        s->drive.gear_effective < -1 || s->drive.gear_effective >= 31) {
        ++gearbox.failures;
        return 0;
    }
    gearbox.elapsed += ms;
    gearbox.selected |= 1u << (1 + s->drive.gear);
    gearbox.engaged |= 1u << (1 + s->drive.gear_effective);
    if (gearbox.pass) return 0;
    *control = gearbox.control;
    return 1;
}

int GearboxProbe(const char *args, MmlReply *reply, void *) {
    const auto p = json::parse(args);
    const auto op = p.value("op", "read");
    auto *car = H->player_car(M);
    MmlGearboxState state{sizeof state};
    const bool driven = H->car_gearbox_state(M, car, &state) != 0;
    int ok = 0;
    if (op == "hold" || op == "provide") {
        MmlGearboxControl control{sizeof control, p.value("flags", 0u), p.value("gear", 0), p.value("pedal", 0.f)};
        const auto priority = p.value("priority", 0);
        if (op == "hold") ok = H->car_gearbox_set(M, car, priority, &control);
        else if ((ok = H->car_gearbox_provider(M, priority, Transmission, &gearbox)) != 0) {
            gearbox = {};
            gearbox.control = control;
            gearbox.pass = p.value("pass", false);
        }
    } else if (op == "release") ok = H->car_gearbox_provider(M, 0, nullptr, nullptr);
    else if (op == "read") ok = 1;
    return Reply(reply, {{"ok",ok},{"driven",driven},{"calls",gearbox.calls},{"elapsed",gearbox.elapsed},
        {"selected",gearbox.selected},{"engaged",gearbox.engaged},{"failures",gearbox.failures},
        {"gear",state.drive.gear},{"effective",state.drive.gear_effective},{"max",state.drive.gear_max},
        {"auto",state.automatic},{"limit",state.clutch_limit},{"flags",state.flags},{"target",state.target},
        {"result",state.result},{"pedal",state.pedal}});
}

int RoadProbe(const char *, MmlReply *reply, void *) {
    void *player = H->human_player(M);
    int seat = -1;
    void *taxi = player ? H->road_seat_of(M, player, &seat) : nullptr;
    MmlRoadSeat seats[MML_ROAD_MAX_SEATS]{};
    const int count = H->road_seats(M, taxi, seats, MML_ROAD_MAX_SEATS);
    json r = {{"driver", seat == 0 && count > 0 && seats[0].owner == player}, {"seats", count},
              {"taxi", H->road_car_flags(M, taxi)}};
    float origin[16]{};
    if (!taxi || !H->frame_world(M, H->actor_frame(M, taxi), origin)) return Reply(reply, r);
    MmlVec3 point{origin[12]+3.f, origin[13]+.2f, origin[14]+7.f};
    void *car = H->actor_spawn(M, MML_ACTOR_CAR, "Bolt Ace Tudor", &point, nullptr);
    point.x += 3.f;
    void *human = H->actor_spawn(M, MML_ACTOR_HUMAN, "Paulie", &point, nullptr);
    if (car && human) {
        const int n = H->road_seats(M, car, nullptr, 0);
        r["flags"] = H->road_car_flags(M, car);
        r["count"] = n;
        r["bounds"] = n >= 2 && n <= MML_ROAD_MAX_SEATS && !H->road_seats(M, car, nullptr, 1) &&
            H->road_seats(M, car, seats, 1) == n && seats[0].usable && !seats[0].owner &&
            !H->road_car_flags(M, human) && !H->road_seat_of(M, human, nullptr);
        r["living"] = !H->road_seat_attach(M, human, car, 0);
        MmlHumanHit hit{};
        hit.dir.z = -1;
        hit.pos = point;
        hit.damage = 1000;
        H->human_hit(M, human, &hit);
        MmlActorState state{};
        state.size = sizeof state;
        r["dead"] = H->actor_state(M, human, &state) && !state.alive;
        float before[16]{}, after[16]{};
        auto *frame = H->actor_frame(M, human);
        const bool got = H->frame_world(M, frame, before) != 0;
        r["invalid"] = !H->road_seat_attach(M, human, taxi, 0) && !H->road_seat_attach(M, human, car, n);
        r["attached"] = H->road_seat_attach(M, human, car, 1) && H->road_seat_of(M, human, &seat) == car && seat == 1;
        bool pose = got && H->frame_world(M, frame, after);
        for (int i = 0; i < 16; ++i) pose = pose && std::abs(after[i] - before[i]) < .001f;
        r["pose"] = pose;
        r["moved"] = !H->road_seat_move(M, human, car, 0, 1) && H->road_seat_move(M, human, car, 1, 0) &&
            H->road_seat_of(M, human, &seat) == car && seat == 0 &&
            H->road_seats(M, car, seats, MML_ROAD_MAX_SEATS) == n && seats[0].owner == human && !seats[1].owner;
        r["detached"] = H->road_seat_detach(M, human, car) && !H->road_seat_of(M, human, nullptr) &&
            H->road_seats(M, car, seats, MML_ROAD_MAX_SEATS) == n && !seats[0].owner && !seats[1].owner &&
            !H->road_seat_detach(M, human, car);
    }
    if (human) H->actor_remove(M, human);
    if (car) H->actor_remove(M, car);
    return Reply(reply, r);
}
int DroppedItem(const char *args, MmlReply *reply, void *) {
    if (!MML_HAS(H, dropped_item_pickup)) return Reply(reply, {{"ok", false}});
    const auto p = json::parse(args);
    const uint32_t id = p.value("id", 0u);
    const auto op = p.at("op").get<std::string>();
    int ok = 0;
    if (op == "spawn" && MML_HAS(H, dropped_item_spawn)) {
        const auto position = Vec(p.at("pos"));
        std::array<float, 4> rotation{1, 0, 0, 0};
        const float *rotPtr = nullptr;
        if (p.contains("rotation") && !p["rotation"].is_null()) {
            rotation = p["rotation"].get<std::array<float, 4>>();
            rotPtr = rotation.data();
        }
        const uint32_t spawned = H->dropped_item_spawn(
            M, p.at("item").get<int>(), p.value("loaded", -1), p.value("reserve", -1), &position, rotPtr);
        return Reply(reply, {{"ok", spawned != 0}, {"id", spawned}});
    } else if (op == "state" && MML_HAS(H, dropped_items) && MML_HAS(H, dropped_item_state)) {
        MmlDroppedItem item{};
        item.size = sizeof item;
        if (!H->dropped_item_state(M, id, &item)) return Reply(reply, {{"ok", false}});
        const int count = H->dropped_items(M, nullptr, 0);
        std::vector<MmlDroppedItem> items(std::max(0, count));
        bool listed = H->dropped_items(M, items.data(), int(items.size())) == count &&
            std::any_of(items.begin(), items.end(), [&](const MmlDroppedItem &i) {
                return i.size == sizeof i && i.frame && i.frame == item.frame &&
                       i.item == item.item && i.id == item.id && i.phase == item.phase;
            });
        const auto &a = item.bounds_min;
        const auto &b = item.bounds_max;
        bool box = b.x >= a.x && b.y >= a.y && b.z >= a.z && b.x+b.y+b.z > a.x+a.y+a.z;
        return Reply(reply, {{"ok", true}, {"item", item.item}, {"phase", item.phase},
            {"controlled", item.controlled != 0}, {"held", item.held != 0},
            {"listed", listed}, {"valid_box", box}, {"pos", Vec(item.position)}});
    } else if (op == "control" && MML_HAS(H, dropped_item_control)) {
        ok = H->dropped_item_control(M, id, p.value("on", true));
    } else if (op == "grab") {
        ok = H->dropped_item_grab(M, id, true, nullptr);
    } else if (op == "release") {
        const auto velocity = Vec(p.value("velocity", json::array({0, 0, 0})));
        ok = H->dropped_item_grab(M, id, false, &velocity);
    } else if (op == "pose") {
        const auto position = Vec(p.at("pos"));
        const auto rotation = p.value("rotation", std::array<float, 4>{1, 0, 0, 0});
        ok = H->dropped_item_pose(M, id, &position, rotation.data());
    } else if (op == "pickup") {
        ok = H->dropped_item_pickup(M, id);
    }
    return Reply(reply, {{"ok", ok != 0}});
}
struct GetUpSweep {
    void *element, *model, *car;
    MmlVec3 anchor, previous, axis;
    int phase, clip, ticks;
    float distance, advance, step, modelError;
} obstacle;
bool watching;

void WatchGetUp(const MmlEvent *, void *) {
    auto &o = obstacle;
    if (o.phase != 1 && o.phase != 2) return;
    MmlPedestrianState state{sizeof state};
    if (!H->pedestrian_state(M, o.element, &state) || state.ped.model != o.model ||
        (state.animation != 111 && state.animation != 338)) {
        o.phase = -1;
        return;
    }
    const auto p = state.ped.pos;
    const auto dx = p.x - o.previous.x, dz = p.z - o.previous.z;
    if (o.phase == 2) {
        ++o.ticks;
        o.advance = dx * o.axis.x + dz * o.axis.z;
        o.step = std::hypot(dx, dz);
        float m[16]{};
        if (!H->frame_world(M, o.model, m)) { o.phase = -2; return; }
        o.modelError = std::hypot(m[12] - p.x, m[14] - p.z);
        if (o.step > .00001f || o.ticks > 3) o.phase = 3;
        return;
    }
    // Establish the origin once the handover has fitted the clip. Find a placement
    // using the SDK's own collision query, with no executable-specific tick calls.
    if (++o.ticks <= 2 || o.clip != state.animation) {
        o.clip = state.animation;
        o.anchor = o.previous = p;
        return;
    }
    o.previous = p;
    const float len = std::hypot(dx, dz);
    o.distance = std::hypot(p.x - o.anchor.x, p.z - o.anchor.z);
    if (o.distance < .34f || len < .003f) return;
    o.axis = {dx / len, 0, dz / len};
    const float start[]{o.anchor.x, o.anchor.y + .6f, o.anchor.z};
    const float end[]{p.x, p.y + .6f, p.z};
    const float next[]{o.axis.x * .055f, 0, o.axis.z * .055f};
    float hit[3]{};
    o.phase = PlaceGetUpCar(H, M, o.car, start, end, next, hit) ? 2 : -3;
    o.ticks = 0;
}

struct RecoveryProbe {
    unsigned steps, sweeps, hits, before, after, id;
    bool matched;
} recovery;
int CheckMotion(int phase, const MmlPedMotion *, void *) {
    if (phase == MML_PED_STEP_SWEEP) ++recovery.steps;
    if (phase == MML_PED_CAR_SWEEP) ++recovery.sweeps;
    if (phase == MML_PED_CAR_HIT) ++recovery.hits;
    return 0; // observe, leave the game's normal test intact
}
void CarImpact(const MmlPedCarImpact *hit, void *) {
    if (!hit->after) {
        ++recovery.before;
        recovery.id = hit->id;
    } else {
        ++recovery.after;
        recovery.matched = hit->id != 0 && hit->id == recovery.id;
    }
}
int Recovery(const char *args, MmlReply *reply, void *) {
    auto p = json::parse(args);
    const auto op = p.value("op", "state");
    auto *actor = p.contains("actor") ? Actor(p,"actor") : H->human_player(M);
    int rc = 1;
    if (op == "walk_collision") {
        MmlPedestrianState s{sizeof s};
        if (!H->pedestrian_state(M, actor, &s)) return Reply(reply, {{"rc",0}});
        auto start = s.ped.pos, end = start;
        start.y += 1.8f;
        end.y -= 2.f;
        MmlHit baseline{}, filtered{};
        auto ground = MML_WORLD_ALL | MML_WORLD_NO_PEOPLE;
        bool ray = H->world_ray(M, &start.x, &end.x, ground, nullptr, &baseline)
                && H->world_ray(M, &start.x, &end.x, ground, actor, &filtered)
                && filtered.prim == baseline.prim;
        bool sweep = H->world_sweep(M, &start.x, &end.x, .04f, ground, nullptr, &baseline)
                  && H->world_sweep(M, &start.x, &end.x, .04f, ground, actor, &filtered)
                  && filtered.prim == baseline.prim;
        start.y = end.y = s.ped.pos.y + .9f;
        start.x -= .8f;
        end.x += .8f;
        bool body = H->world_ray(M, &start.x, &end.x, MML_WORLD_MOVING, nullptr, &baseline)
                 && (baseline.classes & MML_WORLD_NO_PEOPLE);
        bool excluded = !H->world_ray(M, &start.x, &end.x, MML_WORLD_MOVING, actor, &filtered)
                     || filtered.prim != baseline.prim;
        bool restored = H->world_ray(M, &start.x, &end.x, MML_WORLD_MOVING, nullptr, &filtered)
                     && filtered.prim == baseline.prim;
        return Reply(reply, {{"rc",1},{"ray",ray},{"sweep",sweep},{"body",body},
                             {"excluded",excluded},{"restored",restored}});
    }
    if (op == "obstacle") {
        obstacle = {};
        if (MML_HAS(H, pedestrian_state) && MML_HAS(H, actor_teleport) && MML_HAS(H, frame_world) && MML_HAS(H, world_sweep)) {
            if (!watching) watching = H->subscribe(M, MML_EVENT_MISSION_TICK, WatchGetUp, nullptr) != 0;
            MmlPedestrianState s{sizeof s};
            if (watching && H->pedestrian_state(M, actor, &s)) {
                obstacle.element = actor;
                obstacle.model = s.ped.model;
                obstacle.car = Actor(p,"car");
                obstacle.phase = 1;
            }
        }
        rc = obstacle.phase;
    } else if (op == "release") {
        obstacle = {};
    } else if (op == "subscribe") {
        recovery = {};
        const MmlPedMotionProvider observe{sizeof observe, CheckMotion, CarImpact, nullptr};
        rc = H->ped_motion_provider(M, &observe);
    } else if (op == "unsubscribe") {
        rc = H->ped_motion_provider(M, nullptr);
    } else if (op == "pose" || op == "stale") {
        MmlBone bones[MML_BONE_COUNT]{};
        int count = H->human_skeleton(M, actor, bones, MML_BONE_COUNT);
        if (op == "stale") bones[MML_BONE_PELVIS].frame = nullptr;
        rc = H->human_get_up_pose(M, actor, bones, count, 350);
    } else if (op == "cancel") {
        rc = H->human_get_up_cancel(M, actor);
    } else if (op == "rise") {
        rc = H->human_get_up(M, actor, 450);
    } else if (op == "contact") {
        const auto v = Vec(p.at("velocity")), at = Vec(p.at("pos"));
        rc = H->human_vehicle_contact(M, actor, Actor(p, "car"), &v.x, &at.x);
    }
    return Reply(reply, {{"rc",rc},{"steps",recovery.steps},{"sweeps",recovery.sweeps},
                         {"hits",recovery.hits},{"before",recovery.before},{"after",recovery.after},
                         {"matched",recovery.matched},{"phase",obstacle.phase},{"traversed",obstacle.distance},
                         {"advance",obstacle.advance},{"step",obstacle.step},{"model_error",obstacle.modelError}});
}

int Animation(const char *args, MmlReply *reply, void *) {
    auto p = json::parse(args);
    auto *actor = p.contains("actor") ? Actor(p,"actor") : H->human_player(M);
    const auto op = p.value("op", "state");
    int rc = 1;
    if (op == "replace") {
        const auto own = p.at("own").get<std::string>(), with = p.value("with","");
        rc = H->human_anim_replace(M,actor,own.c_str(),with.empty() ? nullptr : with.c_str());
    } else if (op == "play") {
        rc = H->human_anim_play(M,actor,p.at("name").get<std::string>().c_str(),MML_ANIM_SIMPLE);
    } else if (op == "stop") {
        rc = H->human_anim_stop(M,actor);
    }
    MmlHumanAnim a{sizeof a};
    bool valid = H->human_anim_state(M,actor,&a) != 0;
    return Reply(reply, {{"valid", valid},{"rc",rc},{"playing",a.playing},{"asked",a.asked},
                         {"state",a.state},{"time",a.time_ms},{"length",a.length_ms},{"lying",a.lying}});
}

int ItemSample(const char *, MmlReply *reply, void *) {
    MmlItemDef def{sizeof def,"sdk_test_key","SDK test key",nullptr,16,-1,nullptr};
    const int id = H->item_define(M,&def);
    int mag = 0, reserve = 0;
    if (!id || !H->item_ammo_capacity(id,&mag,&reserve)) return 1;
    return Reply(reply, {{"id",id},{"found",H->item_find(M,def.name)},{"magazine",mag},{"reserve",reserve}});
}

int StatsSample(const char *, MmlReply *reply, void *) {
    MmlStats slot{}, total{};
    MmlProgress p{};
    slot.size = total.size = sizeof slot;
    p.size = sizeof p;
    if (!H->stats_get(M,MML_SAVE_SLOT,&slot) || !H->stats_get(M,MML_SAVE_PROFILE,&total) ||
        !H->profile_progress(M,&p)) return 1;
    return Reply(reply, {{"profile",p.profile},{"saves",p.saves},{"earned",slot.money_earned},
                         {"save_dir",MML_HAS(H, save_dir) ? H->save_dir() : ""},
                         {"spent",slot.money_spent},{"played",slot.played_s},{"total",total.money_earned}});
}

int MeshSample(const char *args, MmlReply *reply, void *) {
    if (!MML_HAS(H, frame_meshes)) return Reply(reply, {{"ok", false}});
    const auto p = json::parse(args);
    auto *frame = Actor(p, "frame");
    if (p.contains("id")) {
        MmlDroppedItem item{sizeof item};
        if (!MML_HAS(H, dropped_item_state) || !H->dropped_item_state(M, p.at("id"), &item)) return Reply(reply, {{"ok", false}});
        frame = item.frame;
    }
    const auto flags = p.value("skinned", false) ? MML_ACTOR_MESH_SKINNED : 0u;
    void *actor = Actor(p, "actor");
    if (actor) {
        if (!MML_HAS(H, actor_meshes_ex) || !MML_HAS(H, actor_frame)) return Reply(reply, {{"ok", false}});
        frame = H->actor_frame(M, actor);
    }
    const int count = H->frame_meshes(M, frame, nullptr, 0, flags);
    if (count <= 0) return Reply(reply, {{"ok", false}});
    std::vector<MmlMeshPiece> pieces(count);
    if (H->frame_meshes(M, frame, pieces.data(), count, flags) != count) return Reply(reply, {{"ok", false}});
    if (actor) {
        std::vector<MmlMeshPiece> again(count);
        if (H->actor_meshes_ex(M, actor, flags, again.data(), count) != count) return Reply(reply, {{"ok", false}});
        for (int i = 0; i < count; ++i) {
            const auto &a = pieces[i], &b = again[i];
            if (a.visual != b.visual || a.vertices != b.vertices || a.triangles != b.triangles ||
                a.version != b.version || a.pos != b.pos || a.index != b.index || a.normal != b.normal)
                return Reply(reply, {{"ok", false}});
        }
    }
    double moment = 0;
    unsigned normals = 0;
    unsigned faces = 0;
    float best = 0;
    MmlVec3 centroid{};
    MmlVec3 lowest{0,std::numeric_limits<float>::max(),0};
    for (const auto &piece : pieces) {
        const auto vertex = [&](unsigned index) {
            const float *local = piece.pos + index * 3;
            const float *m = piece.world;
            return MmlVec3{m[12] + local[0]*m[0] + local[1]*m[4] + local[2]*m[8],
                           m[13] + local[0]*m[1] + local[1]*m[5] + local[2]*m[9],
                           m[14] + local[0]*m[2] + local[1]*m[6] + local[2]*m[10]};
        };
        faces += piece.triangles;
        for (int i = 0; i < piece.vertices; ++i) {
            for (int k = 0; k < 3; ++k) {
                moment += piece.pos[3*i+k] * double((3*i+k)%37+1);
                if (piece.normal && !std::isfinite(piece.normal[3*i+k])) return Reply(reply, {{"ok", false}});
            }
            if (piece.normal) ++normals;
        }
        for (int i = 0; i < piece.triangles * 3; i += 3) {
            const auto a = vertex(piece.index[i]), b = vertex(piece.index[i+1]), c = vertex(piece.index[i+2]);
            for (auto v : {a,b,c}) if (v.y < lowest.y) lowest = v;
            const float projection = std::abs((b.x-a.x)*(c.z-a.z) - (b.z-a.z)*(c.x-a.x));
            if (projection <= best) continue;
            best = projection;
            centroid = {(a.x+b.x+c.x)/3, (a.y+b.y+c.y)/3, (a.z+b.z+c.z)/3};
        }
    }
    return Reply(reply, {{"ok", best > 0 && std::isfinite(moment)}, {"point", Vec(centroid)},
                         {"lowest", Vec(lowest)}, {"faces", faces}, {"moment", moment}, {"normals", normals}});
}
struct DynamicsSample {
    void *frame{}, *actor{}, *previous{};
    std::vector<void *> brass;
    unsigned creates{}, removals{}, nativeCreates{}, nativeRemoves{}, rejected{}, magazines{}, liveShots{}, shells{}, walk{}, touch{}, errors{};
    int refuse{};
    bool block{}, same{}, accept{true};
    MmlVec3 velocity{}, spin{};
} dynamics;

int DynamicsCallback(const MmlPropPhysicsRequest *r, void *u) {
    auto &d = dynamics;
    if (u != &d || !r || r->size != sizeof *r) { ++d.errors; return 0; }
    if (r->op == MML_PROP_PHYSICS_WALK_SWEEP || r->op == MML_PROP_PHYSICS_WALK_TOUCH) {
        auto *w = r->walk;
        if (!w || !w->player || !(w->radius > 0) || w->fraction < 0 || w->fraction > 1) {
            ++d.errors;
            return 0;
        }
        if (r->op == MML_PROP_PHYSICS_WALK_TOUCH) {
            if (r->frame != d.frame || w->frame != d.frame) ++d.errors;
            ++d.touch;
            return 1;
        }
        ++d.walk;
        if (!d.block || !d.frame) return 0;
        const float h = std::hypot(w->delta.x, w->delta.z);
        if (h < 1e-5f || w->fraction < .1f) return 0;
        w->frame = d.frame;
        w->fraction = .08f;
        w->normal = {-w->delta.x/h, 0, -w->delta.z/h};
        w->point = {w->from.x + w->delta.x * w->fraction - w->normal.x*w->radius,
                    w->from.y + w->delta.y * w->fraction,
                    w->from.z + w->delta.z * w->fraction - w->normal.z*w->radius};
        return 1;
    }
    if (r->op == MML_PROP_PHYSICS_CREATE) {
        if (r->native_actor) {
            if (r->flags & MML_PROP_PHYSICS_DEBRIS) {
                if (r->initial.mass != .25f) ++d.errors;
                ++d.magazines;
                return 1;
            }
            if (d.actor || r->initial.mass != 6.f) return 0;
            if (!d.accept) { ++d.rejected; return 0; }
            d.same = d.previous == r->native_actor;
            d.previous = d.actor = r->native_actor;
            d.frame = r->frame;
            auto v = r->initial.velocity;
            d.velocity = {v[0],v[1],v[2]};
            d.spin = r->angular_velocity;
            ++d.nativeCreates;
            return 1;
        }
        if (r->flags != (MML_PROP_PHYSICS_DEBRIS | MML_PROP_PHYSICS_CONTACTS)) return 0;
        if (d.refuse > 0 && !--d.refuse) return 0;
        float w[16]{};
        if (!H->frame_world(M, r->frame, w) || (r->initial.mass != .008f && r->initial.mass != .012f)) {
            ++d.errors;
            return 0;
        }
        auto v = r->initial.velocity;
        if (std::hypot(v[0], v[1], v[2]) > 0.f) ++d.liveShots;
        if (r->initial.mass == .012f) ++d.shells;
        ++d.creates;
        d.brass.push_back(r->frame);
        return 1;
    }
    if (r->op == MML_PROP_PHYSICS_REMOVE) {
        if (r->native_actor) {
            if (d.actor == r->native_actor) {
                if (d.frame != r->frame) ++d.errors;
                ++d.nativeRemoves;
                d.actor = d.frame = nullptr;
            }
            return 1;
        }
        auto it = std::find(d.brass.begin(), d.brass.end(), r->frame);
        if (it == d.brass.end()) ++d.errors;
        else d.brass.erase(it);
        ++d.removals;
        return 1;
    }
    return r->op == MML_PROP_PHYSICS_IMPULSE;
}

int DynamicsProbe(const char *args, MmlReply *reply, void *) {
    auto p = json::parse(args);
    auto &d = dynamics;
    json j;
    if (p.contains("accept")) d.accept = p.at("accept").get<bool>();
    if (p.contains("block")) d.block = p.at("block").get<bool>();
    if (p.contains("on")) {
        const bool on = p.at("on").get<bool>();
        j["invalid"] = !H->prop_physics_provider_ex(M, DynamicsCallback, &d, 0x80000000u);
        j["ok"] = H->prop_physics_provider_ex(M, on ? DynamicsCallback : nullptr, &d, on ?
            (MML_PROP_PHYSICS_NATIVE | MML_PROP_PHYSICS_DEBRIS | MML_PROP_PHYSICS_WALK) : 0);
    }
    if (p.contains("spawn")) {
        std::vector<MmlVec3> pts;
        for (auto &point : p.at("spawn")) pts.push_back(Vec(point));
        if (!pts.empty() && p.value("bad", false)) pts.back().y = std::numeric_limits<float>::quiet_NaN();
        d.refuse = p.value("refuse", 0);
        j["spawned"] = H->prop_spawn_casings(M, pts.empty() ? nullptr : pts.data(), int(pts.size()));
    }
    if (p.contains("contact")) {
        auto point = Vec(p.at("contact"));
        MmlVec3 n{0,1,0};
        auto *frame = d.frame;
        if (p.value("brass", false)) frame = d.brass.empty() ? nullptr : d.brass.front();
        if (p.value("wrong", false)) frame = H->actor_frame(M, H->human_player(M));
        if (p.contains("drop")) {
            MmlDroppedItem item{};
            item.size = sizeof item;
            if (!H->dropped_item_state(M, p.at("drop").get<unsigned>(), &item)) return 1;
            frame = item.frame;
        }
        j["played"] = H->prop_physics_contact(M, frame, &point, &n);
    }
    if (p.contains("pos")) {
        const float q[] = {1,0,0,0};
        auto pos = Vec(p.at("pos"));
        j["shadow"] = H->prop_disable_shadow_receivers(M, d.frame);
        j["pose"] = H->prop_physics_pose(M, d.frame, &pos, q);
        auto v = Vec(p.at("v")), spin = Vec(p.at("spin"));
        j["motion"] = H->prop_physics_motion(M, d.frame, &v, &spin);
        spin.y = std::numeric_limits<float>::quiet_NaN();
        j["nan"] = H->prop_physics_motion(M, d.frame, &v, &spin);
        if (!d.brass.empty()) j["foreign"] = H->prop_physics_motion(M, d.brass.front(), &v, &v);
    }
    if (d.frame) {
        float w[16]{};
        if (!H->frame_world(M, d.frame, w)) return 1;
        j["pos"] = {w[12],w[13],w[14]};
    }
    j["bodies"] = {d.nativeCreates,d.nativeRemoves};
    j["velocity"] = Vec(d.velocity);
    j["spin"] = Vec(d.spin);
    j["same"] = d.same;
    j["rejected"] = d.rejected;
    j["casings"] = {d.creates,d.removals,d.brass.size()};
    j["shots"] = d.liveShots;
    j["shells"] = d.shells;
    j["magazines"] = d.magazines;
    j["walk"] = {d.walk,d.touch};
    j["errors"] = d.errors;
    return Reply(reply, j);
}

struct BodySample {
    void *frame = nullptr;
    unsigned creates{}, pushes{}, removals{}, grips{}, releases{}, cancels{};
} bodySample;
int BodyCallback(const MmlPropPhysicsRequest *r, void *u) {
    if (u != &bodySample || !r || r->size != offsetof(MmlPropPhysicsRequest, walk) ||
        r->frame != bodySample.frame) return 0;
    float matrix[16];
    if (!H->frame_world(M, r->frame, matrix)) return 0;
    switch (r->op) {
    case MML_PROP_PHYSICS_CREATE:
        if (r->initial.mass != 2 || r->initial.velocity[2] != 3) return 0;
        ++bodySample.creates;
        break;
    case MML_PROP_PHYSICS_REMOVE: ++bodySample.removals; break;
    case MML_PROP_PHYSICS_IMPULSE:
        if (r->impulse.y != 4 || fabsf(r->point.x - matrix[12]) > .01f) return 0;
        ++bodySample.pushes;
        break;
    default: return 0;
    }
    return 1;
}
int GripCallback(MmlMod *client, MmlRagdollGrip *r, void *u) {
    if (u != &bodySample || !r || r->size != sizeof *r) return 0;
    if (r->op == MML_RAGDOLL_CANCEL_ALL && !client) { ++bodySample.cancels; return 1; }
    if (!client || client != M) return 0;
    if (r->op == MML_RAGDOLL_GRAB) {
        ++bodySample.grips;
        r->actor = H->human_player(M);
        r->handle = 197;
        r->fraction = .25f;
        return 1;
    }
    if (r->op == MML_RAGDOLL_RELEASE && r->handle == 197 && r->release_velocity &&
        r->release_velocity->z == 5) { ++bodySample.releases; return 1; }
    return 0;
}
int BodyProbe(const char *, MmlReply *reply, void *) {
    bodySample = {};
    auto *actor = H->human_player(M);
    float matrix[16];
    if (!actor || !H->frame_world(M, H->actor_frame(M, actor), matrix))
        return Reply(reply, {{"error", "no player frame"}});
    float p[] = {matrix[12]+3, matrix[13]+5, matrix[14]+3};
    const MmlPropPhysics ph{2, {0,0,3}};
    const float impulse[] = {0,4,0};
    void *native = H->prop_create(M, "2bbat1", nullptr, p, nullptr, 1);
    bool engine = native && H->prop_disable_shadow_receivers(M, native) &&
        H->prop_physics(M, native, &ph) && H->prop_body(M, native) &&
        H->actor_frame(M, H->prop_body(M, native)) == native &&
        H->prop_push(M, native, impulse, nullptr);
    if (native) H->prop_remove(M, native);
    void *f = bodySample.frame = H->prop_create(M, "2bbat1", nullptr, p, nullptr, 1);
    const MmlVec3 next{p[0]+1, p[1], p[2]};
    const float q[] = {1,0,0,0};
    bool registered = H->prop_physics_provider(M, BodyCallback, &bodySample) == 1;
    bool external = f && registered && H->prop_physics(M, f, &ph) && !H->prop_body(M, f) &&
        H->prop_physics_pose(M, f, &next, q) && H->frame_world(M, f, matrix) &&
        fabsf(matrix[12]-next.x) < .01f && H->prop_push(M, f, impulse, nullptr);
    if (registered) H->prop_physics_provider(M, nullptr, nullptr);
    if (f) H->prop_remove(M, f);
    bool grip = false;
    if (H->ragdoll_grip_provider(M, GripCallback, &bodySample)) {
        MmlRagdollGrip query{};
        query.size = sizeof query;
        query.op = MML_RAGDOLL_GRAB;
        grip = H->ragdoll_grip(M, &query) && query.handle == 197 && query.actor == actor && query.fraction == .25f;
        query.op = MML_RAGDOLL_RELEASE;
        const MmlVec3 v{3,4,5};
        query.release_velocity = &v;
        grip = grip && H->ragdoll_grip(M, &query) && query.release_velocity == &v;
        H->ragdoll_grip_provider(M, nullptr, nullptr);
    }
    return Reply(reply, {{"native", engine}, {"external", external}, {"grip", grip},
        {"creates",bodySample.creates},{"removes",bodySample.removals},{"pushes",bodySample.pushes},
        {"grabs",bodySample.grips},{"releases",bodySample.releases},{"cancels",bodySample.cancels}});
}

int PortSample(const char *, MmlReply *reply, void *) {
    json r;
    MmlFrameStats stats{};
    stats.size = sizeof stats;
    struct Prefix { uint32_t size; float avg; uint32_t guard; } prefix{8, 0, 0xabcddcba};
    bool measured = H->frame_stats(M, &stats) &&
        H->frame_stats(M, reinterpret_cast<MmlFrameStats *>(&prefix)) && prefix.size == 8 &&
        prefix.guard == 0xabcddcba && prefix.avg == stats.avg_ms;
    r["frames"] = {{"valid", measured}, {"total", stats.frames}, {"median", stats.median_ms},
                   {"avg", stats.avg_ms}, {"p95", stats.p95_ms}, {"last", stats.last_ms},
                   {"owner", stats.mod_ms}, {"views", stats.views_ms}, {"bridge", stats.bridge_ms}};
    auto doWork = [](void *user) { ++*static_cast<int *>(user); };
    int work = 0;
    uint64_t first = H->scene_owned_submit(M, doWork, &work);
    bool ran = first && !H->scene_owned_submit(M, doWork, &work) &&
        !H->scene_owned_join(M, first + 1, 0) && H->scene_owned_join(M, first, 0) &&
        !H->scene_owned_join(M, first, 0) && work == 1;
    auto last = H->scene_owned_submit(M, doWork, &work);
    r["job"] = ran && last && first != last && !H->scene_owned_join(M, last, 1) &&
        !H->scene_owned_join(M, last, 0) && (work == 1 || work == 2);
    r["files"] = H->game_files(M, "models/*.4ds", nullptr, nullptr);
    struct Sample { int calls = 0; std::string source; } sample;
    r["stopped"] = H->game_files(M, "models/*.4ds", [](const char *name, const char *from, void *u) -> int {
        Sample &s = *static_cast<Sample *>(u);
        if (name && *name && from && *from) {
            s.source = from;
            ++s.calls;
        }
        // A callback may safely ask the SDK another question.
        MmlFrameStats inside{};
        inside.size = sizeof inside;
        return s.calls >= 2 && H->frame_stats(M, &inside);
    }, &sample);
    r["source"] = sample.source;
    MmlSkinMesh mesh{};
    bool good = H->skin_get(M, "Tommy", nullptr, 0, &mesh) && mesh.skin.vertices && mesh.skin.bones &&
        mesh.pos && mesh.normal && mesh.uv && mesh.index && mesh.skin.count && mesh.skin.weight &&
        mesh.skin.bone && mesh.skin.index && mesh.triangles > 0;
    double sum = 0;
    int named = 0;
    if (good) {
        for (unsigned j = 0; j < mesh.skin.bones; ++j)
            if (mesh.skin.bone[j].joint && *mesh.skin.bone[j].joint) ++named;
        for (unsigned v = 0; v < mesh.skin.vertices && good; ++v) {
            sum += mesh.pos[3*v] + mesh.normal[3*v+2] + mesh.uv[2*v+1];
            good = mesh.skin.count[v] <= 8;
            for (unsigned j = 0; good && j < mesh.skin.count[v]; ++j) {
                unsigned i = v * 8 + j;
                good = mesh.skin.index[i] < mesh.skin.bones;
                sum += mesh.skin.index[i] * mesh.skin.weight[i];
            }
        }
        for (int i = 0; i < mesh.triangles * 3 && good; ++i) good = mesh.index[i] < mesh.skin.vertices;
    }
    r["skin"] = {{"valid", good && named && std::isfinite(sum)}, {"joints", named},
                 {"vertices", mesh.skin.vertices}, {"triangles", mesh.triangles}, {"sum", sum}};
    return Reply(reply, r);
}
} // namespace

MML_EXPORT uint32_t mml_mod_api(void) { return MML_API_VERSION; }
MML_EXPORT int mml_mod_load(const MmlHost *h, MmlMod *m) {
    if (!MML_HAS(h, subscribe) || !MML_HAS(h, command) || !MML_HAS(h, reply_append)) return 1;
    H = h;
    M = m;
    if (MML_HAS(h, frame_stats) && MML_HAS(h, scene_owned_submit) && MML_HAS(h, scene_owned_join) &&
        MML_HAS(h, game_files) && MML_HAS(h, skin_get))
        H->command(M,"port_sample","Check frame, task, file and model interfaces",PortSample,nullptr);
    if (MML_HAS(h, skin_get) && MML_HAS(h, skin_set) && MML_HAS(h, skin_gpu))
        H->command(M,"skins","Exercise live skin replacement and GPU requests",Skins,nullptr);
    if (MML_HAS(h, prop_physics_provider) && MML_HAS(h, prop_physics_pose) && MML_HAS(h, prop_disable_shadow_receivers) &&
        MML_HAS(h, prop_body) && MML_HAS(h, prop_push) && MML_HAS(h, prop_physics) && MML_HAS(h, prop_create) &&
        MML_HAS(h, prop_remove) && MML_HAS(h, actor_frame) && MML_HAS(h, human_player) && MML_HAS(h, frame_world) &&
        MML_HAS(h, ragdoll_grip_provider) && MML_HAS(h, ragdoll_grip))
        H->command(M,"bodies","Exercise temporary actors and nested provider callbacks",BodyProbe,nullptr);
    if (MML_HAS(h, prop_physics_provider_ex) && MML_HAS(h, prop_physics_pose) && MML_HAS(h, prop_physics_motion) &&
        MML_HAS(h, prop_physics_contact) && MML_HAS(h, prop_spawn_casings) && MML_HAS(h, prop_disable_shadow_receivers) &&
        MML_HAS(h, frame_world) && MML_HAS(h, actor_frame) && MML_HAS(h, human_player) && MML_HAS(h, dropped_item_state))
        H->command(M,"dynamics","Check native actor handoff, walking, contact audio and debris",DynamicsProbe,nullptr);
    if (MML_HAS(h, road_car_flags) && MML_HAS(h, road_seats) && MML_HAS(h, road_seat_of) &&
        MML_HAS(h, road_seat_attach) && MML_HAS(h, road_seat_move) && MML_HAS(h, road_seat_detach) &&
        MML_HAS(h, actor_frame) && MML_HAS(h, human_player) && MML_HAS(h, actor_spawn) && MML_HAS(h, actor_state) &&
        MML_HAS(h, actor_remove) && MML_HAS(h, human_hit) && MML_HAS(h, frame_world))
        H->command(M,"road","Exercise car seat snapshots and physical transfers",RoadProbe,nullptr);
    if (MML_HAS(h, car_interaction_hook) && MML_HAS(h, car_entry_can) && MML_HAS(h, car_entry_resume) &&
        MML_HAS(h, car_entry_cancel) && MML_HAS(h, car_entry_reserved) && MML_HAS(h, car_pull_occupant) &&
        MML_HAS(h, road_seat_of) && MML_HAS(h, road_seats) && MML_HAS(h, human_player))
        H->command(M,"entry","Observe and defer native car entry",EntryProbe,nullptr);
    if (MML_HAS(h, actors_list) && MML_HAS(h, actor_state) && MML_HAS(h, human_player) &&
        MML_HAS(h, human_corpse_collision))
        H->command(M,"corpse","Suppress and restore native body volumes",CorpseProbe,nullptr);
    if (MML_HAS(h, vehicle_support_hook) && MML_HAS(h, car_wheel_contact) && MML_HAS(h, player_car))
        H->command(M,"support","Report measured support for the driven car",SupportProbe,nullptr);
    if (MML_HAS(h, actors_list) && MML_HAS(h, human_player) && MML_HAS(h, dog_ai_filter) &&
        MML_HAS(h, dog_state) && MML_HAS(h, dog_place) && MML_HAS(h, dog_resume) &&
        MML_HAS(h, dog_bullet_hit) && MML_HAS(h, blood_impact))
        H->command(M,"dog","Test AI, poses and dog hit callbacks",DogProbe,nullptr);
    if (MML_HAS(h, actors_list) && MML_HAS(h, actor_state) && MML_HAS(h, human_player) &&
        MML_HAS(h, world_shapes) && MML_HAS(h, hit_filter) && MML_HAS(h, bullet_shape) &&
        MML_HAS(h, projectile_trace) && MML_HAS(h, projectile_human_hit))
        H->command(M,"bullets","Verify projectile ownership, exclusions and player hits",BallisticProbe,nullptr);
    if (MML_HAS(h, transport_occupant_flags) && MML_HAS(h, road_seat_of) && MML_HAS(h, human_player))
        H->command(M,"riders","Check transport shots and passenger identity",RiderProbe,nullptr);
#ifdef MML_TEST_PACING
    if (MML_HAS(h, pacing_state) && MML_HAS(h, pacing_policy)) {
        H->command(M,"pacing","Observe or request a display clock",Pacing,nullptr);
        H->command(M,"trace","Check native and rendered motion through the SDK",motion::Trace,nullptr);
    }
#endif
    const bool controls = MML_HAS(h, action_slot) && MML_HAS(h, action_held) && MML_HAS(h, camera_action_send) &&
                          MML_HAS(h, camera_provider) && MML_HAS(h, action_capture);
    if (controls) {
        aimSlot = H->action_slot("Aim X");
        H->subscribe(M,MML_EVENT_FRAME,Frame,nullptr);
        H->command(M,"camera","Test native input from a selected camera provider",Camera,nullptr);
    }
    if (MML_HAS(h, gfx_pass) && MML_HAS(h, scene_view) && MML_HAS(h, scene_view_remove)) {
#ifndef MML_TEST_PACING
        stereoPass = H->gfx_pass(M, 500, ObserveStereo, nullptr);
#endif
        H->command(M,"stereo","Observe both scene views in one submission",Stereo,nullptr);
    }
    if (MML_HAS(h, shader_shadows_from) && MML_HAS(h, shader_shadows_fit) && MML_HAS(h, shader_shadows_surface))
        H->command(M,"shadow","Request a scene, height band or finite receiver shadow map",ShadowProbe,nullptr);
    if (MML_HAS(h, car_dynamics) && MML_HAS(h, car_add_velocity) && MML_HAS(h, car_wheel_contact))
        H->command(M,"wheels","Read SDK wheel contacts",Wheels,nullptr);
    if (MML_HAS(h, script_run) && MML_HAS(h, script_state) && MML_HAS(h, script_stop) && MML_HAS(h, human_player))
        H->command(M,"program","Run, stop and observe a mission program",ProgramProbe,nullptr);
    if (MML_HAS(h, railway_motion_state) && MML_HAS(h, railway_carriage_frame) && MML_HAS(h, railway_cabin_ray) &&
        MML_HAS(h, railway_passenger) && MML_HAS(h, railway_set_passenger) && MML_HAS(h, railway_carriage_at) &&
        MML_HAS(h, human_player) && MML_HAS(h, frame_world) && MML_HAS(h, actor_teleport))
        H->command(M,"train","Find a carriage and ride it",Train,nullptr);
    if (MML_HAS(h, actor_scale) && MML_HAS(h, actor_frame) && MML_HAS(h, frame_world) && MML_HAS(h, human_player)) {
        H->subscribe(M,MML_EVENT_RENDER_WORLD,ObserveSize,nullptr);
        H->subscribe(M,MML_EVENT_RENDER_END,ObserveSize,nullptr);
        H->command(M,"sizes","Compare world and restored model size",Sizes,nullptr);
    }
    if (MML_HAS(h, scene_draw_collect) && MML_HAS(h, scene_draw_collect_ex) &&
        MML_HAS(h, scene_draw_collect_features) && MML_HAS(h, scene_draw_observe) &&
        MML_HAS(h, scene_draw_geometry) && MML_HAS(h, scene_draw_billboard)) {
        H->subscribe(M,MML_EVENT_RENDER_WORLD,ReadSources,nullptr);
        H->command(M,"collect","Collect world mesh sources and count valid callbacks",Collect,nullptr);
    }
    if (MML_HAS(h, scene_texture_prefetch) && MML_HAS(h, scene_texture_prefetch_state) &&
        MML_HAS(h, scene_texture_audit) && MML_HAS(h, scene_texture_audit_read) && MML_HAS(h, scene_texture_audit_features))
        H->command(M,"textures","Scan and prefetch native materials or read the texture audit",Textures,nullptr);
    if (MML_HAS(h, scene_residency_camera) && MML_HAS(h, scene_residency_state) && MML_HAS(h, scene_residency))
        H->command(M,"city","Request native streaming domains and inspect availability",City,nullptr);
    if (MML_HAS(h, car_gearbox_state) && MML_HAS(h, car_gearbox_set) &&
        MML_HAS(h, car_gearbox_provider) && MML_HAS(h, player_car))
        H->command(M,"gearbox","Exercise native selector, pedal and per-input callbacks",GearboxProbe,nullptr);
    if (MML_HAS(h, vehicle_contact_threshold))
        H->command(M,"telemetry","Observe native substeps, contacts and FFB arbitration",Telemetry,nullptr);
    if (MML_HAS(h, gfx_pass) && MML_HAS(h, gfx_ui))
        H->command(M,"layers","Observe UI and motion through a graphics pass",Layers,nullptr);
    if (MML_HAS(h, scene_wireframe)) H->command(M,"wire","Test wireframe ownership",Wire,nullptr);
    if (controls && MML_HAS(h, ragdoll_grip))
        H->command(M,"grip","Call the ragdoll grip service",Grip,nullptr);
    if (MML_HAS(h, loading_state) && MML_HAS(h, loading_policy))
        H->command(M,"loading","Exercise loading resources, policy ownership and counters",Loading,nullptr);
    H->command(M,"fault","Exercise the cleanup of a faulted grip client",Fault,nullptr);
    if (MML_HAS(h, dropped_item_grab) && MML_HAS(h, dropped_item_pose) && MML_HAS(h, dropped_item_pickup))
        H->command(M,"dropped_item","Drive a dropped item through the public controller API",DroppedItem,nullptr);
    if (MML_HAS(h, item_define) && MML_HAS(h, item_find) && MML_HAS(h, item_ammo_capacity))
        H->command(M,"item","Define and find an item based on a key",ItemSample,nullptr);
    if (MML_HAS(h, human_anim_play) && MML_HAS(h, human_anim_stop) && MML_HAS(h, human_anim_replace) &&
        MML_HAS(h, human_anim_state) && MML_HAS(h, human_player))
        H->command(M,"anim","Play, replace and read native human animation tracks",Animation,nullptr);
    if (MML_HAS(h, human_player) && MML_HAS(h, human_skeleton) && MML_HAS(h, human_get_up_pose) &&
        MML_HAS(h, human_get_up_cancel) && MML_HAS(h, human_get_up) && MML_HAS(h, ped_motion_provider) &&
        MML_HAS(h, human_vehicle_contact))
        H->command(M,"recovery","Test get-up and observe native pedestrian contacts",Recovery,nullptr);
    if (MML_HAS(h, stats_get) && MML_HAS(h, profile_progress))
        H->command(M,"stats","Read game and profile statistics",StatsSample,nullptr);
    if (MML_HAS(h, frame_meshes))
        H->command(M,"mesh_sample","Sample the live visual triangles of a prop or native item",MeshSample,nullptr);
    return 0;
}
