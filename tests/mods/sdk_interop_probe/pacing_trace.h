// x64 lab observer. Copies only documented SDK data. Keep arithmetic and
// comparisons in tools/race_rust/frame_clock/src/trace.rs.
namespace motion {
struct Sample {
    uint64_t step;
    unsigned valid, wholeMs;
    float dt, held, pressed;
    MmlVec3 points[6];
    float speed, steer;
    int action;
    float fall;
    MmlVec3 velocity;
};
struct Track {
    unsigned samples, changed, pairs, mismatches;
    float maxStep, distance;
    unsigned exactChanges;
    MmlVec3 first;
    float chord;
};
struct Report {
    unsigned updates, worlds, frames, repeats, edges, repeatedEdges, zeros, wholeMs;
    float minDt, maxDt, peakSpeed, peakSteer;
    double elapsed, displayed;
    double heldSeconds, maxErrorMs;
    Track tracks[6];
};
struct Location {
    float ms, held;
    MmlVec3 pos;
    float speed, steer;
    int action;
    float fall;
    MmlVec3 velocity;
    MmlVec3 eye, forward;
    uint64_t step;
};
static_assert(sizeof(Sample) == 128 && sizeof(Report) == 344 && sizeof(Location) == 80);
extern "C" unsigned mml_trace_sample(void *, unsigned, const Sample *, Location *, Report *);

struct Row {
    float at, step, speed, yaw, rpm, brake, clutch, steer, load, vertical;
    unsigned flags;
    float longitudinal;
    int gear, effective;
    unsigned commands;
    unsigned locked;
    int material[4];
    float tire[4], acceleration;
};
struct Ride {
    double elapsed, lost, slip, spin, bottom;
    unsigned moves, invalid, length;
    float high, vertical, lastStep;
    Row largest;
    float previousStep;
    float detailFrom, detailTo;
};
static_assert(sizeof(Row) == 100 && sizeof(Ride) == 176);
extern "C" void mml_ride_sample(Ride *, Row *, const MmlVehicleTelemetry *, unsigned);
struct Ramp {
    uint64_t step;
    double elapsed;
    float duration, maximum, firstDt, firstValue, error, peak;
    unsigned count, presses, reversed;
    float errorAt;
};
static_assert(sizeof(Ramp) == 56);
extern "C" void mml_ride_ramp(Ramp *, uint64_t, uint64_t, float, float, unsigned);
json rampResult(const Ramp &p) {
    return {{"presses",p.presses},{"frames",p.count},{"first_dt",p.firstDt},{"first",p.firstValue},
            {"peak",p.peak},{"error",p.error},{"error_at",p.errorAt},{"reverse_frames",p.reversed}};
}
json rideRow(const Row &a) {
    return {a.at, a.step, a.speed, a.yaw, a.rpm, a.brake, a.clutch, a.steer, a.load, a.vertical, a.flags,
            a.longitudinal, a.gear, a.effective, a.commands};
}

struct Session {
    uint64_t data[96]{};
    Report report{};
    Location path[512]{};
    double shots[128]{};
    unsigned shotCount{};
    uintptr_t walker{};
    int gas, brake, left, right, hand;
    Ramp service, parking;
    bool enabled, car;
    int syncKey = -1;
    bool skipFirst, aligned;
    unsigned gasNs;
    uint64_t cameraStep;
    MmlVec3 cameraEye, forward;
    bool solving;
    Ride ride;
    Row rows[256];
    float handbrake;
};
Session recording{};
bool registered;
bool watchingCamera, selectedCamera;
bool vehicleRegistered;

int ReadCamera(MmlViewCamera *c, void *) {
    MmlPacingState clock{sizeof clock};
    if (recording.enabled && H->pacing_state(M, &clock) && clock.loop == MML_PACE_GAME) {
        const auto *w = c->world;
        recording.cameraStep = clock.steps;
        recording.cameraEye = {w[12], w[13], w[14]};
        recording.forward = {w[8], w[9], w[10]};
    }
    return 0; // Decline the view. Never replace the scene's camera.
}

void Observe(const MmlEvent *e, void *) {
    auto &v = recording;
    if (!v.enabled) return;
    // Test only. The virtual marker and the controls share one input.seq.
    // Renew the probe's own policy on that marker so that a late bridge
    // request cannot rotate a repeating interval list. Ignore the first
    // positive native interval and observe every subsequent game step.
    if (v.syncKey >= 0) {
        if (e->type == MML_EVENT_FRAME && H->key_pressed(v.syncKey)) {
            MmlPacingState p{sizeof p};
            if (H->pacing_state(M, &p) && p.owned && H->pacing_policy(M, nullptr) &&
                H->pacing_policy(M, &p.policy)) {
                v.syncKey = -1;
                v.skipFirst = true;
            }
        }
        return;
    }
    if (v.skipFirst) {
        if (e->type == MML_EVENT_FRAME) {
            v.skipFirst = false;
            v.aligned = true;
        }
        return;
    }
    if (e->type == MML_EVENT_VEHICLE_PHYSICS_STEP) {
        if (v.solving && e->telemetry && e->telemetry->size >= sizeof(MmlVehicleTelemetry)) {
            v.handbrake = e->telemetry->handbrake_force;
            unsigned commands = (H->action_held(v.gas) > 0.f ? 1u : 0u) |
                                (H->action_held(v.brake) > 0.f ? 2u : 0u) |
                                (v.hand >= 0 && H->action_held(v.hand) > 0.f ? 4u : 0u);
            mml_ride_sample(&v.ride, v.rows, e->telemetry, commands);
            if (v.service.duration || v.parking.duration) {
                MmlPacingState p{sizeof p};
                if (H->pacing_state(M, &p) && p.loop == MML_PACE_GAME) {
                    mml_ride_ramp(&v.service, p.steps, p.duration_ns, H->action_held(v.brake),
                                  e->telemetry->brake, e->telemetry->gear < 0);
                    mml_ride_ramp(&v.parking, p.steps, p.duration_ns, H->action_held(v.hand), v.handbrake, 0);
                }
            }
        }
        return;
    }
    if (e->type == MML_EVENT_SHOT) {
        if (e->actor && H->human_player(M) == e->actor && v.shotCount < 128) {
            Sample blank{};
            mml_trace_sample(v.data, 3, &blank, v.path, &v.report);
            v.shots[v.shotCount++] = v.report.elapsed;
        }
        return;
    }
    MmlPacingState clock{sizeof clock};
    if (!H->pacing_state(M, &clock) || clock.loop != MML_PACE_GAME) return;
    unsigned kind = e->type == MML_EVENT_MISSION_TICK ? 0 : e->type == MML_EVENT_RENDER_WORLD ? 1 : 2;
    Sample s{clock.steps, 0, clock.step_ms, e->dt, H->action_held(v.gas), H->action_pressed(v.gas)};
    if (!kind && s.held && !v.gasNs) v.gasNs = clock.duration_ns;
    void *actor = v.car ? H->player_car(M) : H->human_player(M);
    void *walkerFrame = nullptr;
    if (v.walker) {
        actor = nullptr;
        MmlPedestrian list[128]{};
        const int n = H->pedestrians_list(M, list, 128);
        for (int i = 0; i < n && i < 128; ++i) {
            if (reinterpret_cast<uintptr_t>(list[i].element) == v.walker && list[i].spawned && list[i].alive) {
                actor = list[i].element;
                walkerFrame = list[i].model;
                break;
            }
        }
    }
    if (actor) {
        float matrix[16];
        auto *frame = v.walker ? walkerFrame : H->actor_frame(M, actor);
        if (frame && H->frame_world(M, frame, matrix)) {
            s.points[0] = {matrix[12], matrix[13], matrix[14]};
            s.valid |= 1;
        }
        if (!v.car) {
            MmlHumanMotionState motion{sizeof motion};
            if (!v.walker && !kind && MML_HAS(H, human_motion_state) &&
                H->human_motion_state(M, actor, MML_HUMAN_MOTION_VELOCITY, &motion)) {
                s.action = motion.state;
                s.fall = motion.fall_speed;
                s.velocity = motion.world_velocity;
            }
            MmlBone bones[MML_BONE_COUNT];
            if (H->human_skeleton(M, actor, bones, MML_BONE_COUNT) == MML_BONE_COUNT && bones[MML_BONE_R_FOOT].frame) {
                auto p = bones[MML_BONE_R_FOOT].world;
                s.points[1] = {p[12], p[13], p[14]};
                s.valid |= 2;
                if (bones[MML_BONE_R_THIGH].frame) {
                    // A local joint angle distinguishes animation advancement
                    // from translating the whole character with a fixed pose.
                    const auto *q = bones[MML_BONE_R_THIGH].rot;
                    s.points[3] = {q[1], q[2], q[3]};
                    s.valid |= 8;
                }
            }
        } else {
            MmlCarDriveState d{sizeof d};
            if (H->car_drive_state(M, actor, &d)) {
                s.speed = d.speed;
                s.steer = d.steer_angle;
                if (kind == 2) {
                    char line[180];
                    std::snprintf(line, sizeof line, "%.1f FPS  %.1f Hz   %.2f m/s  %.0f rpm  G%d/%d",
                        clock.fps, clock.steps_per_second, d.speed, d.rpm, d.gear, d.gear_effective);
                    H->draw_rect(M, 8, 24, 510, v.solving ? 51 : 35, 0xbf101418, 1);
                    H->draw_text(M, 12, 25, 12, 0xffc0ebffu, MML_FONT_SMALL, MML_DRAW_LEFT, line);
                    std::snprintf(line, sizeof line, "Gas %.2f   Brake %.2f   Steer %.2f / actual %.3f rad   Clutch %.2f",
                        s.held, H->action_held(v.brake), H->action_held(v.right) - H->action_held(v.left),
                        d.steer_angle, d.clutch);
                    H->draw_text(M, 12, 41, 12, 0xffffffffu, MML_FONT_SMALL, MML_DRAW_LEFT, line);
                    if (v.solving) {
                        std::snprintf(line, sizeof line, "Handbrake %.0f N   Last solve %.3f ms   Peak load %.0f N",
                                      v.handbrake, v.ride.lastStep * 1000., v.ride.high);
                        H->draw_text(M, 12, 57, 12, 0xffffffffu, MML_FONT_SMALL, MML_DRAW_LEFT, line);
                    }
                }
            }
        }
    }
    MmlRenderCamera c{sizeof c};
    if (kind == 1 && H->render_camera(&c)) {
        s.points[2] = c.eye;
        s.valid |= 4;
        if (watchingCamera && clock.steps == v.cameraStep) {
            s.points[4] = v.cameraEye;
            s.points[5] = v.forward;
            s.valid |= 48;
        }
    }
    mml_trace_sample(v.data, kind, &s, v.path, &v.report);
}

int Trace(const char *args, MmlReply *reply, void *) {
    auto p = json::parse(args);
    auto &v = recording;
    if (watchingCamera && (p.value("start", false) || p.value("stop", false))) {
        if (!H->camera_provider(M, 100, nullptr, nullptr)) return 1;
        watchingCamera = false;
        v.enabled = false;
    }
    if (p.value("start", false)) {
        v = {};
        v.car = p.value("car", false);
        if (p.contains("sync_key")) {
            if (!v.car || !MML_HAS(H, key_pressed) || !MML_HAS(H, key_code)) return 1;
            v.syncKey = H->key_code(p["sync_key"].get<std::string>().c_str());
            if (v.syncKey < 0) return 1;
        }
        v.solving = v.car && p.value("ride", true);
        v.ride.detailFrom = p.value("detail_from", 0.f);
        v.ride.detailTo = p.value("detail_to", 0.f);
        if (v.solving && !vehicleRegistered) {
            if (!H->subscribe(M,MML_EVENT_VEHICLE_PHYSICS_STEP,Observe,nullptr)) return 1;
            vehicleRegistered = true;
        }
        v.walker = p.value("walker", uintptr_t{});
        if (v.walker && (v.car || !MML_HAS(H, pedestrians_list))) return 1;
        if (!MML_HAS(H, action_slot) || !MML_HAS(H, action_pressed) || !MML_HAS(H, action_held) ||
            !MML_HAS(H, render_camera) || !MML_HAS(H, actor_frame) || !MML_HAS(H, frame_world) ||
            !MML_HAS(H, human_player) || !MML_HAS(H, human_skeleton) ||
            (v.car && (!MML_HAS(H, player_car) || !MML_HAS(H, car_drive_state) ||
                       !MML_HAS(H, draw_text) || !MML_HAS(H, draw_rect)))) return 1;
        v.gas = H->action_slot(v.car ? "Accelerate" : p.value("fire", false) ? "Fire" : "Forwards");
        v.brake = H->action_slot("Brake");
        v.hand = H->action_slot("Handbrake");
        v.service.duration = p.value("brake_ramp", 0.f);
        v.service.maximum = 1.f;
        v.parking.duration = p.value("hand_ramp", 0.f);
        v.parking.maximum = p.value("hand_max", 0.f);
        if ((v.service.duration || v.parking.duration) && v.hand < 0) return 1;
        v.left = H->action_slot("Steer Left");
        v.right = H->action_slot("Steer Right");
        if (v.gas < 0 || (v.car && std::min({v.left, v.right, v.brake}) < 0)) return 1;
        if (!registered) {
            if (!H->subscribe(M,MML_EVENT_SHOT,Observe,nullptr) ||
                !H->subscribe(M,MML_EVENT_MISSION_TICK,Observe,nullptr) ||
                !H->subscribe(M,MML_EVENT_RENDER_WORLD,Observe,nullptr) ||
                !H->subscribe(M,MML_EVENT_FRAME,Observe,nullptr)) return 1;
            registered = true;
        }
        if (p.value("native_camera", false)) {
            if (selectedCamera || !MML_HAS(H, camera_provider) ||
                !H->camera_provider(M, 100, ReadCamera, nullptr)) return 1;
            watchingCamera = true;
        }
        v.enabled = true;
        return Reply(reply, {{"recording", true}});
    }
    if (p.value("stop", false)) v.enabled = false;
    auto &r = v.report;
    Sample blank{};
    auto n = mml_trace_sample(v.data, 3, &blank, v.path, &r);
    json result{{"updates",r.updates},{"worlds",r.worlds},{"frames",r.frames},{"repeats",r.repeats},
        {"edges",r.edges},{"repeated_edges",r.repeatedEdges},{"zeros",r.zeros},{"whole_ms",r.wholeMs},
        {"held_s",r.heldSeconds},{"max_error_ms",r.maxErrorMs},
        {"min_dt",r.minDt},{"max_dt",r.maxDt},{"elapsed",r.elapsed},{"displayed",r.displayed},
        {"peak_speed",r.peakSpeed},{"peak_steer",r.peakSteer}};
    result["aligned"] = v.aligned;
    result["first_gas_ns"] = v.gasNs;
    if (v.solving) {
        const auto &a = v.ride;
        auto &q = result["ride"];
        q = {{"moves",a.moves},{"invalid",a.invalid},{"seconds",a.elapsed},{"lost",a.lost},
             {"slide",a.slip},{"spin",a.spin},{"bottom",a.bottom},{"peak_n",a.high},
             {"peak_y",a.vertical},{"largest",rideRow(a.largest)},{"prior_dt",a.previousStep}};
        if (v.service.duration) q["brake"] = rampResult(v.service);
        if (v.parking.duration) q["hand"] = rampResult(v.parking);
        if (p.value("ride", false)) {
            q["path"] = json::array();
            for (unsigned j = 0; j < a.length && j < std::size(v.rows); ++j) {
                const auto &r = v.rows[j];
                auto row = rideRow(r);
                if (a.detailTo > a.detailFrom) {
                    row.push_back(r.locked);
                    row.push_back(r.material);
                    row.push_back(r.tire);
                    row.push_back(r.acceleration);
                }
                q["path"].push_back(std::move(row));
            }
        }
    }
    if (p.value("fire", false)) {
        result["shots"] = json::array();
        for (unsigned j = 0; j < v.shotCount; ++j) result["shots"].push_back(v.shots[j]);
    }
    unsigned i = 0;
    for (auto k : {"actor", "foot", "eye", "joint", "native_eye", "native_forward"}) {
        const auto &t = r.tracks[i++];
        result[k] = {{"samples",t.samples},{"changed",t.changed},{"pairs",t.pairs},{"misses",t.mismatches},
            {"max_step",t.maxStep},{"distance",t.distance},{"exact",t.exactChanges},{"chord",t.chord}};
    }
    if (p.value("camera_path", false)) {
        auto &views = result["camera_path"];
        views = json::array();
        for (unsigned j = 0; j < n; ++j) {
            const auto &a = v.path[j];
            views.push_back({a.ms, a.held, a.pos.x, a.pos.y, a.pos.z, a.eye.x, a.eye.y, a.eye.z,
                             a.forward.x, a.forward.y, a.forward.z});
        }
    }
    if (p.value("path", false)) {
        result["path"] = json::array();
        for (unsigned j = 0; j < n; ++j) {
            const auto &a = v.path[j];
            result["path"].push_back({a.ms,a.held,a.pos.x,a.pos.y,a.pos.z,a.speed,a.steer});
            if (p.value("motion", false))
                result["motion"].push_back({a.action,a.fall,a.velocity.x,a.velocity.y,a.velocity.z});
        }
    }
    return Reply(reply, result);
}
} // namespace motion
