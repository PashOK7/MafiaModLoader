#include "mml/mml.h"
#include "json.hpp"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <vector>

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
    return reinterpret_cast<void *>(std::strtoul(p.value(key, "0").c_str(), nullptr, 16));
}
int Reply(MmlReply *reply, const json &value) {
    const auto text = value.dump();
    H->reply_append(reply, text.c_str(), text.size());
    return 0;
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
void ObserveStereo(const MmlGfxFrame *frame, void *) {
    unsigned fresh = 0;
    for (unsigned i = 0; i < frame->view_count; ++i) {
        const auto &v = frame->views[i];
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
        if (!H->camera_provider(M, 100, p["on"].get<bool>() ? MainCamera : nullptr, nullptr)) return 1;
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
int Stereo(const char *args, MmlReply *reply, void *) {
    const auto p = json::parse(args);
    if (p.value("start", false)) for (auto &id : eyes) if (!id) id = H->scene_view(M, 320, 256, EyeCamera, &id);
    json views = json::array();
    for (int i = 0; i < 2; ++i) {
        const auto &v = observations[i];
        views.push_back({{"handle", eyes[i]}, {"draws", v.draws}, {"eye", v.eye},
                         {"projection_x", v.horizontalOffset}, {"texture", v.texture}});
    }
    return Reply(reply, {{"frames", stereoFrames}, {"views", views}});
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

int Telemetry(const char *args, MmlReply *reply, void *) {
    if (!MML_HAS(H, ffb_device)) return 1;
    const auto p = json::parse(args);
    if (p.value("start", false)) {
        if (!stepsOn) stepsOn = H->subscribe(M, MML_EVENT_VEHICLE_PHYSICS_STEP, ObserveDrive, nullptr);
        if (!contactsOn) contactsOn = H->subscribe(M, MML_EVENT_VEHICLE_CONTACT, ObserveDrive, nullptr);
        if (!ticksOn) ticksOn = H->subscribe(M, MML_EVENT_MISSION_TICK, ObserveDrive, nullptr);
        if (!crashOn) crashOn = H->subscribe(M, MML_EVENT_CAR_CRASH, ObserveDrive, nullptr);
    }
    if (p.value("reset", false)) drive = {};
    if (p.contains("mute") && !H->ffb_mute(M, p.at("mute").get<bool>())) return 1;
    if (p.contains("threshold") && !H->vehicle_contact_threshold(M, p.at("threshold").get<float>())) return 1;
    MmlFfbState ffb{sizeof ffb};
    MmlFfbDevice device{sizeof device};
    if (!H->ffb_state(M, &ffb)) return 1;
    const bool rejects = !H->vehicle_contact_threshold(M, -1) &&
        !H->vehicle_contact_threshold(M, std::numeric_limits<float>::quiet_NaN()) && !H->ffb_device(M, -1, &device);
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
        {"owned",ffb.owned}, {"muted",ffb.muted}, {"driver",ffb.driver_present}});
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
int DroppedItem(const char *args, MmlReply *reply, void *) {
    if (!MML_HAS(H, dropped_item_pickup)) return Reply(reply, {{"ok", false}});
    const auto p = json::parse(args);
    const uint32_t id = p.at("id");
    const auto op = p.at("op").get<std::string>();
    int ok = 0;
    if (op == "grab") {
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
int MeshSample(const char *args, MmlReply *reply, void *) {
    if (!MML_HAS(H, frame_meshes)) return Reply(reply, {{"ok", false}});
    const auto p = json::parse(args);
    auto *frame = Actor(p, "frame");
    if (p.contains("id")) {
        MmlDroppedItem item{sizeof item};
        if (!H->dropped_item_state(M, p.at("id"), &item)) return Reply(reply, {{"ok", false}});
        frame = item.frame;
    }
    const int count = H->frame_meshes(M, frame, nullptr, 0, 0);
    if (count <= 0) return Reply(reply, {{"ok", false}});
    std::vector<MmlMeshPiece> pieces(count);
    if (H->frame_meshes(M, frame, pieces.data(), count, 0) != count) return Reply(reply, {{"ok", false}});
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
        for (int i = 0; i < piece.triangles * 3; i += 3) {
            const auto a = vertex(piece.index[i]), b = vertex(piece.index[i+1]), c = vertex(piece.index[i+2]);
            for (auto v : {a,b,c}) if (v.y < lowest.y) lowest = v;
            const float projection = std::abs((b.x-a.x)*(c.z-a.z) - (b.z-a.z)*(c.x-a.x));
            if (projection <= best) continue;
            best = projection;
            centroid = {(a.x+b.x+c.x)/3, (a.y+b.y+c.y)/3, (a.z+b.z+c.z)/3};
        }
    }
    return Reply(reply, {{"ok", best > 0}, {"point", Vec(centroid)}, {"lowest", Vec(lowest)}, {"faces", faces}});
}
} // namespace

MML_EXPORT uint32_t mml_mod_api(void) { return MML_API_VERSION; }
MML_EXPORT int mml_mod_load(const MmlHost *h, MmlMod *m) {
    if (!MML_HAS(h, ragdoll_grip)) return 1;
    H = h;
    M = m;
    aimSlot = H->action_slot("Aim X");
    H->subscribe(M,MML_EVENT_FRAME,Frame,nullptr);
    H->gfx_pass(M, 500, ObserveStereo, nullptr);
    H->command(M,"camera","Test native input from a selected camera provider",Camera,nullptr);
    H->command(M,"stereo","Observe both scene views in one submission",Stereo,nullptr);
    H->command(M,"wheels","Read SDK wheel contacts",Wheels,nullptr);
    H->command(M,"telemetry","Observe native substeps, contacts and FFB arbitration",Telemetry,nullptr);
    H->command(M,"grip","Call the ragdoll grip service",Grip,nullptr);
    H->command(M,"fault","Exercise the cleanup of a faulted grip client",Fault,nullptr);
    H->command(M,"dropped_item","Drive a dropped item through the public controller API",DroppedItem,nullptr);
    H->command(M,"mesh_sample","Sample the live visual triangles of a prop or native item",MeshSample,nullptr);
    return 0;
}
