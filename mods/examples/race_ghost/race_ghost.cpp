#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>
#include "json.hpp"
#include "mml/game/game.h"
#include "mml/mml.h"

namespace {
using json = nlohmann::json;
using Point = std::array<float, 3>;
using Rotation = std::array<float, 4>;
struct Pose {
    Point position;
    Rotation rotation;  // w, x, y, z
    float steer, roll;
    bool braking;
};
struct Part {
    void *frame = nullptr;
    Rotation rest{};
};
struct CarParts {
    std::array<Part, 4> wheels{};
    std::array<Part, 2> steering{};
    std::vector<void *> brakes;
};
struct ExtraGhost {
    void *prop;
    std::vector<Pose> poses;
    size_t index;
    int marker;
    CarParts parts;
    json gateTag;
};
struct TimingGate {
    std::array<double, 2> centre, forward, bounds;
};
struct ManualLap {
    std::array<double, 2> previous;
    double clockMs, startMs, lapMs;
    float speedKmh;
    uint32_t grass, offAsphalt, grassSeen, offAsphaltSeen, gatesPassed, phase, primed, finishArmed;
};
extern "C" void mml_manual_lap_step(ManualLap *, const TimingGate *, size_t,
                                   float, float, uint32_t, float, uint32_t, uint32_t);
extern "C" double mml_ghost_gate_crossing(const TimingGate *, float, float, float, float);
struct GatePlayback {
    void *car = nullptr;
    void *frame = nullptr;
    std::vector<TimingGate> gates;
    std::array<float, 2> previous{};
    size_t next = 0;
    double clockMs = 0;
    double startMs = -1;
    json tag;
};
enum class PathPhase { All, Past, Future };
struct Path {
    std::vector<Point> points;
    std::vector<bool> valid;
    std::vector<uint32_t> colors;
    std::vector<float> stations;
    PathPhase phase;
    uint32_t color;
    bool dashed;
    float range, fade;
};

const MmlHost *host;
MmlMod *mod;
void *prop;
void *follow;
void *pathAnchor;
std::vector<Pose> poses;
size_t index;
int elapsedMs, stepMs;
bool finished;
bool held;
int accelerateSlot = -1;
bool waitingForNeutral;
void *manualCar;
void *manualFrame;
std::vector<uint8_t> manualRelease;
std::vector<TimingGate> lapGates;
ManualLap lap{};
GatePlayback gatePlayback;
using SolveWheels = void (__fastcall *)(void *, void *, const float *, float, const float *, char);
SolveWheels nextSolveWheels;
uint32_t stepGrass, stepOffAsphalt;
unsigned restarts;
int marker;
std::vector<ExtraGhost> extras;
bool hideFollow;
std::vector<void *> hiddenActors;
CarParts parts;
std::vector<Path> paths;
std::vector<std::array<float, 2>> pathRoad;
size_t pathStation;
size_t worldSegments;
size_t peakFutureSegments;
size_t peakStaticSegments;
bool routeLegend;

void FrameGone(void *frame, void *);
int Tag(const json &data, void *frame);

void ClearParts(CarParts &car, bool unwatch) {
    if (unwatch) {
        for (const Part &wheel : car.wheels) if (wheel.frame) host->frame_watch(mod, wheel.frame, nullptr, nullptr);
        for (const Part &hub : car.steering) if (hub.frame) host->frame_watch(mod, hub.frame, nullptr, nullptr);
        for (void *lamp : car.brakes) if (lamp) host->frame_watch(mod, lamp, nullptr, nullptr);
    }
    car = {};
}

std::vector<void *> Children(void *root) {
    std::vector<void *> children(host->frame_children(mod, root, 1, nullptr, 0));
    host->frame_children(mod, root, 1, children.data(), static_cast<int>(children.size()));
    return children;
}

std::string PartName(const char *name) {
    std::string part(name);
    if (const auto dot = part.rfind('.'); dot != std::string::npos) part.erase(0, dot + 1);
    return part;
}

constexpr std::array<const char *, 4> wheelNames{"WHL0", "WHR0", "WHL1", "WHR1"};

std::string ModelName(std::string name) {
    if (const auto slash = name.find_last_of("/\\"); slash != std::string::npos) name.erase(0, slash + 1);
    for (auto &ch : name) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return name;
}

void *GeometrySource(const json &data, const std::string &model) {
    const auto actor = data.value("geometry_actor", data.value("manual_actor", uintptr_t{0}));
    if (!actor || !MML_HAS(host, frame_local_scale) || !MML_HAS(host, model_file) ||
        !MML_HAS(host, actor_state))
        throw std::runtime_error("a ghost needs an initialized live car as geometry_actor");
    MmlActorState state{sizeof(state)};
    if (!host->actor_state(mod, reinterpret_cast<void *>(actor), &state) ||
        !state.alive || state.kind != MML_ACTOR_CAR || !state.frame)
        throw std::runtime_error("the ghost geometry actor is not a live car");
    char file[512]{};
    const int length = host->model_file(mod, state.frame, file, sizeof(file));
    if (length <= 0 || length >= sizeof(file) || ModelName(file) != ModelName(model))
        throw std::runtime_error("the ghost and its geometry actor must use the same car model");
    return state.frame;
}

void CopyCarGeometry(void *source, void *ghost) {
    std::unordered_map<std::string, void *> originals;
    for (void *frame : Children(source)) {
        MmlFrameInfo info{sizeof(info)};
        if (!host->frame_info(mod, frame, &info) || !info.name) continue;
        const auto name = PartName(info.name);
        if (info.type != 1 && !name.starts_with("DWH")) continue;
        const auto [part, added] = originals.try_emplace(name, frame);
        if (!added) part->second = nullptr;
    }
    std::array<bool, wheelNames.size()> copied{};
    for (void *frame : Children(ghost)) {
        MmlFrameInfo info{sizeof(info)};
        if (!host->frame_info(mod, frame, &info) || !info.name) continue;
        const auto name = PartName(info.name);
        const auto part = originals.find(name);
        if (part == originals.end() || !part->second) continue;
        MmlFrameInfo native{sizeof(native)};
        MmlFrameLocalPose pose{sizeof(pose)};
        if (!host->frame_info(mod, part->second, &native) || native.type != info.type ||
            !host->frame_local_pose(mod, part->second, &pose)) continue;
        const auto on = host->frame_is_on(mod, part->second);
        if (!host->frame_local_write(mod, frame, &pose.pos, pose.rotation) ||
            !host->frame_local_scale(mod, frame, &pose.scale) ||
            (on >= 0 && !host->frame_set_on(mod, frame, on)))
            throw std::runtime_error("could not copy the native car geometry");
        for (size_t i = 0; i < wheelNames.size(); ++i) if (name == wheelNames[i]) copied[i] = true;
    }
    if (!std::all_of(copied.begin(), copied.end(), [](bool matched) { return matched; }))
        throw std::runtime_error("native geometry did not match all four wheels");
    if (!host->frame_refresh(mod, ghost, 0))
        throw std::runtime_error("could not refresh the ghost geometry");
}

CarParts FindParts(void *root) {
    CarParts car;
    constexpr const char *steering[] = {"DWHL0", "DWHR0"};
    for (void *frame : Children(root)) {
        MmlFrameInfo info{sizeof(info)};
        if (!host->frame_info(mod, frame, &info) || !info.name) continue;
        const auto name = PartName(info.name);
        const auto bind = [&](Part &part) {
            if (!host->frame_watch(mod, frame, FrameGone, nullptr)) return;
            part.frame = frame;
            std::copy_n(info.rotation, part.rest.size(), part.rest.begin());
        };
        for (size_t i = 0; i < car.wheels.size(); ++i) if (name == wheelNames[i]) bind(car.wheels[i]);
        for (size_t i = 0; i < car.steering.size(); ++i) {
            if (name != steering[i]) continue;
            Part &hub = car.steering[i];
            bind(hub);
            if (!hub.frame) continue;
            // The copied hub may already be steered. Keep its rest tilt and remove its local yaw.
            const auto [w, x, y, z] = hub.rest;
            const float length = std::hypot(w, y);
            if (length > 1.e-6f) {
                const float c = w / length, s = -y / length;
                hub.rest = {length, c*x + s*z, 0.f, c*z - s*x};
            }
        }
        if (name.starts_with("LIGHTBI") && host->frame_watch(mod, frame, FrameGone, nullptr))
            car.brakes.push_back(frame);
    }
    return car;
}

bool HasWheels(const CarParts &car) {
    return std::all_of(car.wheels.begin(), car.wheels.end(), [](const Part &wheel) { return wheel.frame != nullptr; });
}

Rotation TurnPart(const Rotation &r, float angle, bool steer) {
    const float c = std::cos(angle * .5f), s = std::sin(angle * .5f);
    const auto [w, x, y, z] = r;
    if (steer) return {c*w - s*y, c*x + s*z, c*y + s*w, c*z - s*x};
    return {c*w - s*x, c*x + s*w, c*y - s*z, c*z + s*y};
}

bool ShowParts(void *root, const CarParts &car, const Pose &pose) {
    if (!HasWheels(car)) return false;
    std::array<Rotation, 6> rotations;
    std::array<MmlFramePoseWrite, 6> writes;
    int count = 0;
    const auto add = [&](const Part &part, float angle, bool steer) {
        if (!part.frame) return;
        rotations[count] = TurnPart(part.rest, angle, steer);
        writes[count] = {part.frame, nullptr, rotations[count].data()};
        ++count;
    };
    for (const Part &wheel : car.wheels) add(wheel, pose.roll, false);
    // Native vehicle steering uses the opposite sign from the hub's local Y rotation.
    for (const Part &hub : car.steering) add(hub, -pose.steer, true);
    if (!host->frame_pose_batch(mod, root, writes.data(), count)) return false;
    for (void *lamp : car.brakes) if (lamp) host->frame_set_on(mod, lamp, pose.braking);
    return true;
}

int Reply(MmlReply *reply) {
    auto state = json{{"active", prop != nullptr}, {"tick", index}, {"elapsed_ms", elapsedMs},
                      {"samples", poses.size()}, {"finished", finished}, {"held", held},
                      {"waiting_for_accelerate", accelerateSlot >= 0},
                      {"manual", manualCar != nullptr}, {"grass_wheels", lap.grass},
                      {"grass_seen", lap.grassSeen}, {"restarts", restarts},
                      {"ghosts", prop ? 1 + extras.size() : 0}, {"world_segments", worldSegments},
                      {"peak_future_segments", peakFutureSegments}, {"peak_static_segments", peakStaticSegments},
                      {"path_count", paths.size()}};
    if (!gatePlayback.gates.empty()) {
        state["waiting_for_start_gate"] = gatePlayback.startMs < 0.;
        state["visible"] = prop && gatePlayback.startMs >= 0.;
        state["start_gate_s"] = gatePlayback.startMs < 0. ? json(nullptr) : json(gatePlayback.startMs / 1000.);
    }
    if (manualCar) {
        state["telemetry"] = {
            {"speed_kmh", lap.speedKmh}, {"off_asphalt_wheels", lap.offAsphalt},
            {"off_asphalt_seen", lap.offAsphaltSeen},
            {"lap_phase", !lapGates.empty() ? (lap.phase == 2 ? "finished" : lap.phase == 1 ? "timed" : "run-up") : "disabled"},
            {"lap_ms", lap.phase ? json(lap.lapMs) : json(nullptr)},
            {"gates_passed", lap.gatesPassed}, {"gates_expected", lapGates.empty() ? 0 : lapGates.size() - 1}
        };
    }
    if (prop) {
        state["animated_wheels"] = std::count_if(parts.wheels.begin(), parts.wheels.end(),
                                                 [](const Part &wheel) { return wheel.frame != nullptr; });
        state["brake_lamps"] = parts.brakes.size();
        state["braking"] = poses[index].braking;
        if (!extras.empty()) {
            auto details = json::array();
            for (const auto &extra : extras) {
                details.push_back({{"tick", extra.index}, {"samples", extra.poses.size()},
                    {"visible", gatePlayback.gates.empty() || gatePlayback.startMs >= 0.},
                    {"start_gate_s", state.value("start_gate_s", json(nullptr))},
                    {"animated_wheels", std::count_if(extra.parts.wheels.begin(), extra.parts.wheels.end(),
                        [](const Part &wheel) { return wheel.frame != nullptr; })}});
            }
            state["comparisons"] = std::move(details);
        }
    }
    float world[16];
    if (prop && host->frame_world(mod, prop, world)) {
        state["position"] = {world[12], world[13], world[14]};
        state["forward"] = {world[8], world[9], world[10]};
    }
    const auto result = state.dump();
    host->reply_append(reply, result.c_str(), result.size());
    return 0;
}

void Stop(bool remove = true) {
    host->camera_override(mod, nullptr, nullptr);
    if (follow && hideFollow) host->frame_view_on(mod, follow, 0, -1);
    hideFollow = false;
    for (void *frame : hiddenActors) {
        if (!frame) continue;
        host->frame_view_on(mod, frame, 0, -1);
        host->frame_watch(mod, frame, nullptr, nullptr);
    }
    hiddenActors.clear();
    if (pathAnchor && pathAnchor != follow && pathAnchor != gatePlayback.frame)
        host->frame_watch(mod, pathAnchor, nullptr, nullptr);
    pathAnchor = nullptr;
    if (follow) host->frame_watch(mod, follow, nullptr, nullptr);
    if (manualFrame && manualFrame != follow) host->frame_watch(mod, manualFrame, nullptr, nullptr);
    if (gatePlayback.frame && gatePlayback.frame != follow)
        host->frame_watch(mod, gatePlayback.frame, nullptr, nullptr);
    gatePlayback = {};
    manualCar = manualFrame = nullptr;
    manualRelease.clear();
    if (nextSolveWheels) {
        host->unhook(mod, game::Exe().vehicleWheelsColl);
        nextSolveWheels = nullptr;
    }
    lapGates.clear();
    lap = {};
    stepGrass = stepOffAsphalt = 0;
    restarts = 0;
    if (marker && remove) host->hud_marker_remove(mod, marker);
    marker = 0;
    ClearParts(parts, remove);
    for (auto &extra : extras) ClearParts(extra.parts, remove);
    if (prop && remove) host->prop_remove(mod, prop);
    if (remove) {
        for (const auto &extra : extras) {
            if (extra.marker) host->hud_marker_remove(mod, extra.marker);
            host->prop_remove(mod, extra.prop);
        }
    }
    extras.clear();
    prop = follow = nullptr;
    poses.clear();
    paths.clear();
    pathRoad.clear();
    pathStation = 0;
    worldSegments = 0;
    peakFutureSegments = 0;
    peakStaticSegments = 0;
    routeLegend = false;
    if (remove && MML_HAS(host, draw_world)) host->draw_world(mod, nullptr);
    index = 0;
    elapsedMs = 0;
    finished = false;
    held = false;
    accelerateSlot = -1;
    waitingForNeutral = false;
}

constexpr float gasDeadzone = .05f;

void WaitForGas(int slot) {
    accelerateSlot = slot;
    waitingForNeutral = slot >= 0 && host->action_held(slot) > gasDeadzone;
    held = slot >= 0;
}

bool PlacePose(void *frame, const CarParts &car, const Pose &pose) {
    if (!host->prop_place(mod, frame, pose.position.data(), pose.rotation.data(), 0)) return false;
    return ShowParts(frame, car, pose);
}

void SampleManual(uint32_t ms) {
    if (game::PlayerCar() == manualCar) {
        const game::Car car(manualCar);
        const auto position = car.Position();
        mml_manual_lap_step(&lap, lapGates.data(), lapGates.size(), position.x, position.z,
                            ms, car.Speed(), stepGrass, stepOffAsphalt);
    }
    stepGrass = stepOffAsphalt = 0;
}

void PrimeManual() {
    lap = {};
    stepGrass = stepOffAsphalt = 0;
    SampleManual(0);
}

bool ResetRun() {
    void *player = game::Player();
    if (!prop || !manualCar || !player) return false;
    const int gas = host->action_slot("Accelerate");
    if (gas < 0) return false;
    // The native restore must run without the player attached to the car.
    if (game::PlayerCar()) {
        game::ForceExitCar(player);
        if (game::PlayerCar()) return false;
    }
    const bool restored = game::CarStateLoad(manualCar, manualRelease);
    if (!host->actor_seat(mod, player, manualCar, 0) || game::PlayerCar() != manualCar || !restored) return false;
    if (!PlacePose(prop, parts, poses.front())) { Stop(); return false; }
    for (auto &extra : extras) {
        if (!PlacePose(extra.prop, extra.parts, extra.poses.front())) { Stop(); return false; }
        extra.index = 0;
    }
    index = pathStation = 0;
    elapsedMs = 0;
    finished = false;
    PrimeManual();
    ++restarts;
    WaitForGas(gas);
    return true;
}

void ResetKey(void *) {
    if (manualCar && !ResetRun()) host->log(mod, MML_LOG_WARN, "could not restore the manual race release");
}

void __fastcall ObserveWheels(void *vehicle, void *edx, const float *up, float dt, const float *down, char flags) {
    nextSolveWheels(vehicle, edx, up, dt, down, flags);
    if (!manualCar || game::PlayerCar() != manualCar) return;
    const game::Car car(manualCar);
    if (car.Vehicle() != vehicle) return;
    constexpr int wheelContactMaterial = 0xB4; // The native S_wheel contact in both builds.
    constexpr uint32_t grassMaterial = 5;
    constexpr uint32_t asphaltMaterial = 1;
    for (int i = 0; i < std::min(car.WheelCount(), 32); ++i) {
        void *wheel = car.Wheel(i);
        if (!wheel || !(game::at<const uint32_t>(wheel, game::kWheelFlags) & game::kWheelOnGround)) continue;
        const auto surface = game::at<const uint32_t>(wheel, wheelContactMaterial);
        if (surface == grassMaterial) stepGrass |= 1u << i;
        else if (surface != asphaltMaterial && surface <= 255) stepOffAsphalt |= 1u << i;
    }
}

int Camera(MmlViewCamera *camera, void *) {
    float player[16], ghost[16];
    if (!prop || !host->frame_world(mod, prop, ghost)) return 0;
    if (!follow || !host->frame_world(mod, follow, player)) std::copy_n(ghost, 16, player);
    const float separation = std::hypot(player[12] - ghost[12], player[14] - ghost[14]);
    const float forwardLength = std::hypot(ghost[8], ghost[10]);
    if (forwardLength < .01f) return 0;
    const float x = ghost[8] / forwardLength, z = ghost[10] / forwardLength;
    const float back = 7.6f + .16f * separation, side = 3.9f + .12f * separation;
    const Point eye = {ghost[12] - back * x + side * z,
                       ghost[13] + 3.2f + .17f * separation,
                       ghost[14] - back * z - side * x};
    const Point target = {std::lerp(ghost[12], player[12], .34f) + x,
                          std::lerp(ghost[13], player[13], .34f) + .7f,
                          std::lerp(ghost[14], player[14], .34f) + z};
    for (int i = 0; i < 3; ++i) {
        camera->world[8 + i] = target[i] - eye[i];
        camera->world[12 + i] = eye[i];
    }
    camera->world[4] = 0;
    camera->world[5] = 1;
    camera->world[6] = 0;
    camera->flags |= MML_VIEW_OWN_SECTOR;
    return 1;
}

void Event(const MmlEvent *event, void *) {
    if (event->type == MML_EVENT_MISSION_CLOSE) {
        // The host has already released the mission's props.
        Stop(false);
    } else if (prop && event->type == MML_EVENT_MISSION_TICK && event->dt > 0) {
        if (!HasWheels(parts) || std::any_of(extras.begin(), extras.end(),
                [](const ExtraGhost &extra) { return !HasWheels(extra.parts); })) {
            Stop();
            return;
        }
        const auto ms = static_cast<int>(std::lround(event->dt * 1000.f));
        if (!gatePlayback.gates.empty()) {
            auto &sync = gatePlayback;
            if (!sync.car) { Stop(); return; }
            if (sync.startMs < 0.) {
                const auto position = game::Car(sync.car).Position();
                const double fraction = mml_ghost_gate_crossing(&sync.gates[sync.next],
                    sync.previous[0], sync.previous[1], position.x, position.z);
                sync.previous = {position.x, position.z};
                if (fraction >= 0. && ++sync.next == sync.gates.size()) {
                    sync.startMs = sync.clockMs + ms * fraction;
                    if (!host->frame_set_on(mod, prop, 1)) { Stop(); return; }
                    marker = Tag(sync.tag, prop);
                    for (auto &extra : extras) {
                        if (!host->frame_set_on(mod, extra.prop, 1)) { Stop(); return; }
                        extra.marker = Tag(extra.gateTag, extra.prop);
                    }
                    held = false;
                }
                sync.clockMs += ms;
                return;
            }
            sync.clockMs += ms;
        }
        if (manualCar) SampleManual(ms);
        if (accelerateSlot >= 0) {
            const bool accelerating = host->action_held(accelerateSlot) > gasDeadzone;
            if (!accelerating) waitingForNeutral = false;
            if (waitingForNeutral || !accelerating) return;
            accelerateSlot = -1;
            held = false;
        }
        if (held) return;
        if (finished && gatePlayback.gates.empty()) return;
        if (gatePlayback.startMs >= 0.)
            elapsedMs = static_cast<int>(gatePlayback.clockMs - gatePlayback.startMs);
        else elapsedMs += ms;
        const auto next = std::min(static_cast<size_t>(elapsedMs / stepMs), poses.size() - 1);
        if (next != index) {
            if (!PlacePose(prop, parts, poses[next])) {
                Stop();
                return;
            }
            index = next;
        }
        finished = index + 1 == poses.size();
        for (auto &extra : extras) {
            const auto tick = std::min(static_cast<size_t>(elapsedMs / stepMs), extra.poses.size() - 1);
            if (tick == extra.index) continue;
            if (!PlacePose(extra.prop, extra.parts, extra.poses[tick])) {
                Stop();
                return;
            }
            extra.index = tick;
        }
    }
}

void FrameGone(void *frame, void *) {
    if (frame == follow) follow = nullptr;
    if (frame == pathAnchor) pathAnchor = nullptr;
    if (frame == gatePlayback.frame) gatePlayback.frame = gatePlayback.car = nullptr;
    if (frame == manualFrame) { manualFrame = manualCar = nullptr; manualRelease.clear(); }
    std::replace(hiddenActors.begin(), hiddenActors.end(), frame, static_cast<void *>(nullptr));
    const auto forget = [&](CarParts &car) {
        for (Part &wheel : car.wheels) if (wheel.frame == frame) wheel.frame = nullptr;
        for (Part &hub : car.steering) if (hub.frame == frame) hub.frame = nullptr;
        for (void *&lamp : car.brakes) if (lamp == frame) lamp = nullptr;
    };
    forget(parts);
    for (auto &extra : extras) forget(extra.parts);
}

void DrawPaths(const MmlEvent *, void *) {
    if (manualCar && game::PlayerCar() == manualCar) {
        const auto line = [](float y, uint32_t color, const char *text) {
            host->draw_text(mod, 32.f, y, 15.f, color, MML_FONT_SMALL, MML_DRAW_LEFT, text);
        };
        constexpr uint32_t white = 0xFFF2F2F2, grassColor = 0xFFFF846B, offColor = 0xFFFFCD77;
        char speed[48], time[64];
        std::snprintf(speed, sizeof(speed), "%.0f km/h", lap.speedKmh);
        host->draw_rect(mod, 22.f, 44.f, 262.f, lapGates.empty() ? 80.f : 101.f, 0xE51B2025, 1);
        line(51.f, white, speed);
        if (!lapGates.empty()) {
            if (lap.phase) {
                const auto ms = static_cast<unsigned>(std::llround(lap.lapMs));
                std::snprintf(time, sizeof(time), "%s  %u:%02u.%03u",
                              lap.phase == 2 ? "FINISH" : "LAP", ms / 60000, ms / 1000 % 60, ms % 1000);
            } else {
                std::snprintf(time, sizeof(time), "RUN-UP  |  waiting for start");
            }
            line(71.f, white, time);
        }
        const float y = lapGates.empty() ? 71.f : 91.f;
        const char *grassStatus = lap.grass ? (lap.phase == 2 ? "GRASS NOW  |  after finish" : "ON GRASS")
                                          : lap.grassSeen ? "GRASS CONTACT RECORDED" : nullptr;
        const char *offStatus = lap.offAsphalt ? (lap.phase == 2 ? "OFF ASPHALT NOW  |  after finish" : "OFF ASPHALT")
                                            : lap.offAsphaltSeen ? "OFF ASPHALT RECORDED" : nullptr;
        line(y, grassStatus ? grassColor : offStatus ? offColor : white,
             grassStatus ? grassStatus : offStatus ? offStatus : "NO GRASS OR OFF-ASPHALT CONTACT");
        if (lap.phase == 2 && (lap.grassSeen || lap.offAsphaltSeen)) {
            line(y + 18.f, lap.grassSeen ? grassColor : offColor,
                 lap.grassSeen ? "LAP  |  grass contact" : "LAP  |  off-asphalt contact");
        } else if (grassStatus && offStatus) {
            line(y + 18.f, offColor, offStatus);
        }
        line(y + 36.f, white, lap.phase == 2 && lap.gatesPassed + 1 < lapGates.size()
                            ? "GATE MISSED  |  Ctrl+R restart" : "Ctrl+R restart");
    }
    worldSegments = 0;
    if (paths.empty()) return;
    Point position{};
    float world[16];
    if (pathAnchor && host->frame_world(mod, pathAnchor, world)) {
        std::copy_n(world + 12, 3, position.begin());
    } else if (prop && pathRoad.empty()) {
        position = poses[index].position;
    } else {
        return;
    }
    float station = 0.f;
    if (!pathRoad.empty()) {
        const auto distance = [&](size_t i) {
            const float dx = pathRoad[i][0] - position[0], dz = pathRoad[i][1] - position[2];
            return dx * dx + dz * dz;
        };
        while (pathStation + 1 < pathRoad.size() && distance(pathStation + 1) <= distance(pathStation))
            ++pathStation;
        if (pathStation == 0) {
            station = 0.f;
        } else {
            const auto &a = pathRoad[pathStation - 1], &b = pathRoad[pathStation];
            const float dx = b[0] - a[0], dz = b[1] - a[1];
            station = static_cast<float>(pathStation) - 1.f +
                std::clamp(((position[0] - a[0]) * dx + (position[2] - a[1]) * dz) /
                           std::max(.001f, dx * dx + dz * dz), 0.f, 1.f);
        }
    }
    size_t futureSegments = 0;
    for (const auto &path : paths) {
        size_t first = path.phase == PathPhase::Future ? index + 1 : 1;
        size_t end = path.phase == PathPhase::Past ? std::min(path.points.size(), index + 1) : path.points.size();
        if (!path.stations.empty()) {
            const auto begin = path.stations.begin();
            first = std::max<size_t>(1, std::lower_bound(begin, path.stations.end(),
                station + (path.phase == PathPhase::Future ? .5f : -5.f)) - begin);
            end = std::upper_bound(begin, path.stations.end(), station + 60.f) - begin;
        }
        for (size_t i = first; i < end; ++i) {
            if (!path.valid[i - 1] || !path.valid[i] || (path.dashed && (i / 3) % 2)) continue;
            const auto &a = path.points[i - 1], &b = path.points[i];
            const float dx = b[0] - position[0], dz = b[2] - position[2];
            const float distanceSquared = dx * dx + dz * dz;
            if (distanceSquared > path.range * path.range) continue;
            MmlDrawShape line{};
            line.size = sizeof(line);
            line.kind = MML_DRAW_LINE;
            std::copy(a.begin(), a.end(), line.a);
            std::copy(b.begin(), b.end(), line.b);
            const auto color = path.colors.empty() ? path.color : path.colors[i];
            float alpha = static_cast<float>(color >> 24);
            if (path.fade > 0.f) alpha *= std::clamp((path.range - std::sqrt(distanceSquared)) / path.fade, 0.f, 1.f);
            line.color = (color & 0xFFFFFFu) | (static_cast<uint32_t>(alpha) << 24);
            if (line.color >> 24 && host->draw_world(mod, &line)) {
                ++worldSegments;
                futureSegments += path.phase == PathPhase::Future;
            }
        }
    }
    peakFutureSegments = std::max(peakFutureSegments, futureSegments);
    peakStaticSegments = std::max(peakStaticSegments, worldSegments - futureSegments);
    if (!pathRoad.empty()) {
        struct Legend { const char *label; uint32_t color; };
        constexpr Legend wheels[] = {{"Handbrake", 0xFFFF587D}, {"Brake", 0xFFFFAE57}, {"Clutch", 0xFF65B9FF},
                                     {"Throttle", 0xFF63F2B5}, {"Coast", 0xFFB8BDC7}, {"Asphalt edge", 0xFFFF6CF0}};
        constexpr Legend route[] = {{"Planned line", 0xFF5DF5FF}, {"Asphalt edge", 0xFFFF6CF0}};
        const auto drawLegend = [&](const char *title, const auto &entries) {
            host->draw_rect(mod, 647.f, 22.f, 137.f, 40.f + 14.f * std::size(entries), 0xE818222D, 1);
            host->draw_text(mod, 658.f, 30.f, 14.f, 0xFFF0F4F8, MML_FONT_SMALL, MML_DRAW_LEFT, title);
            float y = 51.f;
            for (const auto &entry : entries) {
                host->draw_line(mod, 658.f, y + 7.f, 671.f, y + 7.f, entry.color);
                host->draw_text(mod, 679.f, y, 12.f, 0xFFF0F4F8, MML_FONT_SMALL, MML_DRAW_LEFT, entry.label);
                y += 14.f;
            }
        };
        if (routeLegend) drawLegend("Race route", route);
        else drawLegend("Planned wheel paths", wheels);
    }
}

std::vector<Pose> ReadPoses(const json &data) {
        if (data.value("pose_source", std::string{}) != "native_body" || !data.contains("motion"))
            throw std::runtime_error("ghost playback needs recorded native body orientation and wheel motion");
        const auto &samples = data.at("poses");
        if (!samples.is_array() || samples.size() < 2)
            throw std::runtime_error("expected at least two poses");
        std::vector<Pose> pending;
        pending.reserve(samples.size());
        for (const auto &sample : samples) {
            if (!sample.is_array() || sample.size() != 12)
                throw std::runtime_error("expected position and three basis vectors");
            Pose pose{};
            for (int i = 0; i < 3; ++i) {
                pose.position[i] = sample.at(i).get<float>();
                if (!std::isfinite(pose.position[i])) throw std::runtime_error("invalid position");
            }
            float basis[16] = {};
            for (int axis = 0; axis < 3; ++axis) {
                float norm = 0;
                for (int i = 0; i < 3; ++i) {
                    const float value = sample.at(3 + 3 * axis + i).get<float>();
                    basis[4 * axis + i] = value;
                    norm += value * value;
                }
                if (!(norm > .99f && norm < 1.01f)) throw std::runtime_error("invalid basis");
            }
            for (int axis = 0; axis < 3; ++axis) {
                const float *left = basis + 4 * axis, *right = basis + 4 * ((axis + 1) % 3);
                if (std::abs(left[0] * right[0] + left[1] * right[1] + left[2] * right[2]) > .01f)
                    throw std::runtime_error("invalid basis");
            }
            const float handed = (basis[1] * basis[6] - basis[2] * basis[5]) * basis[8] +
                                 (basis[2] * basis[4] - basis[0] * basis[6]) * basis[9] +
                                 (basis[0] * basis[5] - basis[1] * basis[4]) * basis[10];
            if (!(handed > .98f)) throw std::runtime_error("invalid body orientation handedness");
            basis[15] = 1;
            if (!host->frame_quat_from_matrix(mod, basis, pose.rotation.data()))
                throw std::runtime_error("could not convert pose rotation");
            pending.push_back(pose);
        }
        if (data.contains("motion")) {
            const auto &motion = data.at("motion");
            if (!motion.is_array() || motion.size() != pending.size())
                throw std::runtime_error("motion must contain an entry for each pose");
            for (size_t i = 0; i < pending.size(); ++i) {
                const auto &entry = motion[i];
                if (!entry.is_array() || entry.size() != 3)
                    throw std::runtime_error("expected steering, wheel rotation and brake lamps");
                auto &pose = pending[i];
                pose.steer = entry[0].get<float>();
                pose.roll = entry[1].get<float>();
                pose.braking = entry[2].get<bool>();
                if (!std::isfinite(pose.steer) || !std::isfinite(pose.roll))
                    throw std::runtime_error("invalid wheel motion");
            }
        }
        float distance = 0.f;
        bool turningWheels = false;
        for (size_t i = 1; i < pending.size(); ++i) {
            const auto &before = pending[i - 1], &after = pending[i];
            if (!after.braking) distance += std::hypot(after.position[0] - before.position[0],
                after.position[1] - before.position[1], after.position[2] - before.position[2]);
            turningWheels |= std::abs(after.roll - before.roll) > 0.001f;
        }
        if (distance > .5f && !turningWheels)
            throw std::runtime_error("moving ghost has no wheel rotation samples");
        return pending;
}

int Tag(const json &data, void *frame) {
    if (!data.value("marker", true)) return 0;
    const auto label = data.value("label", std::string("GHOST"));
    const auto color = data.value("color", 0xFF91D8FFu);
    const MmlHudMarker tag = {sizeof(tag), {0, 1.55f, 0}, frame, MML_MARKER_SCREEN,
                              color, 0, 10, label.c_str()};
    return host->hud_marker_add(mod, &tag);
}

void *CreateGhost(const std::string &model, const Pose &pose, float opacity) {
    if (!(opacity > 0.f && opacity <= 1.f)) throw std::runtime_error("invalid ghost opacity");
    void *frame = host->prop_create(mod, model.c_str(), nullptr, pose.position.data(), pose.rotation.data(), 1);
    if (!frame) throw std::runtime_error("could not create ghost model");
    if (MML_HAS(host, prop_disable_shadow_receivers) && !host->prop_disable_shadow_receivers(mod, frame)) {
        host->prop_remove(mod, frame);
        throw std::runtime_error("could not disable ghost shadow reception");
    }
    if (opacity < 1.f) {
        std::vector<void *> children(host->frame_children(mod, frame, 1, nullptr, 0));
        host->frame_children(mod, frame, 1, children.data(), static_cast<int>(children.size()));
        // I3D_object::SetTransparency, the same verified slot on both LS3DF builds.
        using SetTransparency = int(__stdcall *)(void *, float);
        for (void *child : children) {
            MmlFrameInfo info{sizeof(info)};
            if (!host->frame_info(mod, child, &info) || info.type != 1) continue;
            const auto vtable = *static_cast<void ***>(child);
            reinterpret_cast<SetTransparency>(vtable[0x84 / 4])(child, opacity);
        }
    }
    return frame;
}

std::vector<TimingGate> ReadGates(const json &input, size_t minimum) {
    if (!input.is_array() || input.size() < minimum || input.size() > 1024)
        throw std::runtime_error("expected ordered timing gates");
    std::vector<TimingGate> gates;
    for (const auto &item : input) {
        TimingGate gate{item.at("centre_xz").get<std::array<double, 2>>(),
                        item.at("forward_xz").get<std::array<double, 2>>(),
                        item.at("bounds_m").get<std::array<double, 2>>()};
        const auto length = std::hypot(gate.forward[0], gate.forward[1]);
        if (!std::isfinite(length) || std::abs(length - 1.) > .001 ||
            !std::all_of(gate.centre.begin(), gate.centre.end(), [](double v) { return std::isfinite(v); }) ||
            !std::all_of(gate.bounds.begin(), gate.bounds.end(), [](double v) { return std::isfinite(v); }) ||
            gate.bounds[0] > gate.bounds[1])
            throw std::runtime_error("expected a unit gate direction and ordered lateral bounds");
        gates.push_back(gate);
    }
    return gates;
}

void CheckTimingLine(const Pose &pose, const TimingGate &line) {
    const double x = pose.position[0] - line.centre[0], z = pose.position[2] - line.centre[1];
    const double lateral = x * line.forward[1] - z * line.forward[0];
    if (std::abs(x * line.forward[0] + z * line.forward[1]) > .02 ||
        lateral < line.bounds[0] || lateral > line.bounds[1])
        throw std::runtime_error("gate-synced ghost must begin on the timing line");
}

int Start(const char *args, MmlReply *reply, void *) {
    bool replacing = false;
    try {
        const auto data = json::parse(args ? args : "{}");
        const auto model = data.at("model").get<std::string>();
        const int ms = data.at("step_ms").get<int>();
        const auto actor = data.value("follow_actor", uintptr_t{0});
        const auto driver = data.value("manual_actor", uintptr_t{0});
        const bool hide = data.value("hide_follow", false);
        int gas = -1;
        if (data.value("wait_for_accelerate", false)) {
            gas = host->action_slot("Accelerate");
            if (gas < 0) throw std::runtime_error("Accelerate action is unavailable");
        }
        if (hide && (!actor || !MML_HAS(host, frame_view_on)))
            throw std::runtime_error("cannot hide the chase target on this host");
        if (ms < 1 || ms > 50) throw std::runtime_error("expected a step from 1 to 50 ms");
        auto pending = ReadPoses(data);
        void *geometry = GeometrySource(data, model);
        std::vector<TimingGate> gates;
        if (data.contains("lap_gates")) {
            if (!driver)
                throw std::runtime_error("lap_gates needs a manual car, a start line and ordered control gates");
            gates = ReadGates(data.at("lap_gates"), 2);
        }
        GatePlayback pendingGate;
        if (data.contains("start_gate_sync")) {
            if (driver || gas >= 0 || data.value("hold", false))
                throw std::runtime_error("gate-synced playback requires its own start trigger");
            const auto &sync = data.at("start_gate_sync");
            pendingGate.car = reinterpret_cast<void *>(sync.at("actor").get<uintptr_t>());
            pendingGate.gates = ReadGates(sync.at("gates"), 1);
            MmlActorState state{sizeof(state)};
            if (!pendingGate.car || !MML_HAS(host, actor_state) ||
                !host->actor_state(mod, pendingGate.car, &state) ||
                !state.alive || state.kind != MML_ACTOR_CAR || !state.frame ||
                !game::Detect(host->module_base("LS3DF.dll")))
                throw std::runtime_error("gate-synced playback needs a live timing car");
            pendingGate.frame = state.frame;
            CheckTimingLine(pending.front(), pendingGate.gates.back());
            const auto position = game::Car(pendingGate.car).Position();
            pendingGate.previous = {position.x, position.z};
            pendingGate.tag = {{"marker", data.value("marker", true)},
                               {"label", data.value("label", std::string("GHOST"))},
                               {"color", data.value("color", 0xFF91D8FFu)}};
        }
        replacing = true;
        Stop();
        if (driver) {
            auto *car = reinterpret_cast<void *>(driver);
            if (gas < 0 || !game::Detect(host->module_base("LS3DF.dll")) || !game::Exe().humanForceExitCar
                || game::PlayerCar() != car
                || !game::CarStateSave(car, &manualRelease))
                throw std::runtime_error("manual ghost needs a seated player and a saved release");
            auto *frame = host->actor_frame(mod, car);
            if (!frame || !host->frame_watch(mod, frame, FrameGone, nullptr))
                throw std::runtime_error("could not watch the manual race car");
            manualCar = car;
            manualFrame = frame;
            lapGates = std::move(gates);
            if (!game::Exe().vehicleWheelsColl || !host->hook(mod, game::Exe().vehicleWheelsColl,
                    reinterpret_cast<void *>(&ObserveWheels), reinterpret_cast<void **>(&nextSolveWheels)))
                throw std::runtime_error("could not observe native wheel contacts");
            PrimeManual();
        }
        prop = CreateGhost(model, pending.front(), data.value("opacity", 1.f));
        poses = std::move(pending);
        CopyCarGeometry(geometry, prop);
        parts = FindParts(prop);
        if (!ShowParts(prop, parts, poses.front()))
            throw std::runtime_error("could not initialize the four animated ghost wheels");
        stepMs = ms;
        WaitForGas(gas);
        held = gas >= 0 || data.value("hold", false);
        if (pendingGate.car) {
            gatePlayback = std::move(pendingGate);
            if (!host->frame_watch(mod, gatePlayback.frame, FrameGone, nullptr) ||
                !host->frame_set_on(mod, prop, 0))
                throw std::runtime_error("could not arm the hidden gate-synced ghost");
            held = true;
        } else marker = Tag(data, prop);
        if (actor) {
            follow = host->actor_frame(mod, reinterpret_cast<void *>(actor));
            if (!follow || !host->frame_watch(mod, follow, FrameGone, nullptr)) {
                Stop();
                throw std::runtime_error("could not follow the two cars");
            }
            if (hide && !host->frame_view_on(mod, follow, 0, 0))
                throw std::runtime_error("could not hide the chase target");
            hideFollow = hide;
        }
        if ((actor || data.value("chase", false)) && !host->camera_override(mod, Camera, nullptr))
            throw std::runtime_error("could not install the chase camera");
        if (data.contains("hide_actors")) {
            const auto &actors = data.at("hide_actors");
            if (!actors.is_array() || actors.size() > 23 || !MML_HAS(host, frame_view_on))
                throw std::runtime_error("expected up to 23 actors to hide in the main view");
            hiddenActors.reserve(actors.size());
            for (const auto &id : actors) {
                auto *frame = host->actor_frame(mod, reinterpret_cast<void *>(id.get<uintptr_t>()));
                if (!frame || frame == follow || std::find(hiddenActors.begin(), hiddenActors.end(), frame) != hiddenActors.end())
                    throw std::runtime_error("invalid actor to hide");
                if (!host->frame_watch(mod, frame, FrameGone, nullptr))
                    throw std::runtime_error("could not watch hidden actor");
                hiddenActors.push_back(frame);
                if (!host->frame_view_on(mod, frame, 0, 0))
                    throw std::runtime_error("could not hide actor from main view");
            }
        }
        return Reply(reply);
    } catch (const std::exception &error) {
        if (replacing) Stop();
        host->reply_error(reply, error.what());
        return 1;
    }
}

int Add(const char *args, MmlReply *reply, void *) {
    void *frame = nullptr;
    CarParts partsToAdd;
    try {
        if (!prop || index != 0 || gatePlayback.startMs >= 0. || extras.size() >= 23 || !MML_HAS(host, prop_disable_shadow_receivers))
            throw std::runtime_error("start a paused ghost group first (up to 24 cars)");
        const auto data = json::parse(args ? args : "{}");
        const auto model = data.at("model").get<std::string>();
        auto pending = ReadPoses(data);
        const bool synced = !gatePlayback.gates.empty();
        if (synced) {
            if (data.at("step_ms").get<int>() != stepMs) throw std::runtime_error("ghost sample step differs");
            CheckTimingLine(pending.front(), gatePlayback.gates.back());
        } else if (pending.size() != poses.size()) throw std::runtime_error("ghost trace length differs");
        void *geometry = GeometrySource(data, model);
        extras.reserve(extras.size() + 1);
        frame = CreateGhost(model, pending.front(), data.value("opacity", 1.f));
        CopyCarGeometry(geometry, frame);
        partsToAdd = FindParts(frame);
        if (!ShowParts(frame, partsToAdd, pending.front()))
            throw std::runtime_error("could not initialize the four animated ghost wheels");
        if (synced && !host->frame_set_on(mod, frame, 0))
            throw std::runtime_error("could not hide the gate-synced comparison ghost");
        const auto newMarker = synced ? 0 : Tag(data, frame);
        json gateTag;
        if (synced) gateTag = {{"marker", data.value("marker", true)},
            {"label", data.value("label", std::string("GHOST"))}, {"color", data.value("color", 0xFF91D8FFu)}};
        extras.push_back({frame, std::move(pending), 0, newMarker, std::move(partsToAdd), std::move(gateTag)});
        frame = nullptr;
        return Reply(reply);
    } catch (const std::exception &error) {
        ClearParts(partsToAdd, true);
        if (frame) host->prop_remove(mod, frame);
        host->reply_error(reply, error.what());
        return 1;
    }
}

int Paths(const char *args, MmlReply *reply, void *) {
    try {
        if (!MML_HAS(host, draw_world)) throw std::runtime_error("world drawing is unavailable");
        const auto data = json::parse(args ? args : "{}");
        const bool showRouteLegend = data.value("route_legend", false);
        const auto actor = data.value("anchor_actor", uintptr_t{0});
        auto stationRoad = data.value("road_xz", std::vector<std::array<float, 2>>{});
        const auto initialStation = data.value("anchor_station", size_t{0});
        if ((!prop && stationRoad.empty()) || (!stationRoad.empty() &&
            (!actor || stationRoad.size() < 2 || stationRoad.size() > 4096 ||
             !std::all_of(stationRoad.begin(), stationRoad.end(), [](const auto &p) {
                 return std::isfinite(p[0]) && std::isfinite(p[1]);
             }))))
            throw std::runtime_error("paths need a ghost or a route with a live anchor");
        if (initialStation && initialStation >= stationRoad.size())
            throw std::runtime_error("the initial path station is outside the route");
        const auto &items = data.at("paths");
        if (!items.is_array() || items.size() > 12) throw std::runtime_error("expected up to 12 paths");
        std::vector<Path> pending;
        for (const auto &item : items) {
            const auto phase = item.value("phase", std::string("all"));
            if (phase != "past" && phase != "future" && phase != "all")
                throw std::runtime_error("unknown path phase");
            Path path{{}, {}, {}, {}, phase == "past" ? PathPhase::Past : phase == "future" ? PathPhase::Future : PathPhase::All,
                      item.at("color").get<uint32_t>(), item.value("dashed", false),
                      item.value("range_m", 180.f), item.value("fade_m", 0.f)};
            if (!(path.range > 0.f && path.range <= 1000.f && path.fade >= 0.f && path.fade <= path.range))
                throw std::runtime_error("invalid path range or fade");
            const auto &points = item.at("points");
            if (!points.is_array() || points.size() > 4096) throw std::runtime_error("expected up to 4096 points");
            if (!stationRoad.empty()) {
                path.stations = item.at("stations").get<std::vector<float>>();
                if (phase == "past" || path.stations.size() != points.size() ||
                    !std::is_sorted(path.stations.begin(), path.stations.end()) ||
                    !std::all_of(path.stations.begin(), path.stations.end(), [&](float value) {
                        return value >= 0.f && value <= static_cast<float>(stationRoad.size() - 1);
                    }))
                    throw std::runtime_error("invalid route stations");
            }
            if (item.contains("colors")) {
                const auto &colors = item.at("colors");
                if (!colors.is_array() || colors.size() != points.size())
                    throw std::runtime_error("expected one color per path point");
                path.colors = colors.get<std::vector<uint32_t>>();
            }
            for (const auto &point : points) {
                const auto value = point.is_null() ? Point{} : point.get<Point>();
                if (!std::all_of(value.begin(), value.end(), [](float v) { return std::isfinite(v); }))
                    throw std::runtime_error("invalid path point");
                path.points.push_back(value);
                path.valid.push_back(!point.is_null());
            }
            pending.push_back(std::move(path));
        }
        auto *anchor = actor ? host->actor_frame(mod, reinterpret_cast<void *>(actor)) : nullptr;
        if (actor && (!anchor || (anchor != pathAnchor && anchor != follow &&
            !host->frame_watch(mod, anchor, FrameGone, nullptr))))
            throw std::runtime_error("could not watch the path anchor");
        if (pathAnchor && pathAnchor != anchor && pathAnchor != follow && pathAnchor != gatePlayback.frame)
            host->frame_watch(mod, pathAnchor, nullptr, nullptr);
        pathAnchor = anchor;
        paths = std::move(pending);
        pathRoad = std::move(stationRoad);
        pathStation = initialStation;
        peakFutureSegments = 0;
        peakStaticSegments = 0;
        routeLegend = showRouteLegend;
        return Reply(reply);
    } catch (const std::exception &error) {
        host->reply_error(reply, error.what());
        return 1;
    }
}

int Status(const char *, MmlReply *reply, void *) { return Reply(reply); }
int Reset(const char *, MmlReply *reply, void *) {
    if (ResetRun()) return Reply(reply);
    host->reply_error(reply, "could not restore the manual race release");
    return 1;
}
int Play(const char *, MmlReply *reply, void *) {
    if (!gatePlayback.gates.empty() && gatePlayback.startMs < 0.) {
        host->reply_error(reply, "the timing car must cross the start line");
        return 1;
    }
    held = false;
    accelerateSlot = -1;
    return Reply(reply);
}
int End(const char *, MmlReply *reply, void *) { Stop(); return Reply(reply); }
}

MML_EXPORT int mml_mod_load(const MmlHost *api, MmlMod *owner) {
    host = api;
    mod = owner;
    if (!MML_HAS(host, frame_pose_batch)) return 1;
    if (!host->hotkey(mod, "Ctrl+R", ResetKey, nullptr)) return 1;
    host->subscribe(mod, MML_EVENT_MISSION_TICK, Event, nullptr);
    host->subscribe(mod, MML_EVENT_MISSION_CLOSE, Event, nullptr);
    host->subscribe(mod, MML_EVENT_RENDER_WORLD, DrawPaths, nullptr);
    host->command(mod, "start", "Replay a collision-free car model from fixed-step poses", Start, nullptr);
    host->command(mod, "add", "Add another collision-free car to a paused group", Add, nullptr);
    host->command(mod, "status", "Read playback position and mission time", Status, nullptr);
    host->command(mod, "reset", "Restore the manual race car and ghost to release", Reset, nullptr);
    host->command(mod, "play", "Release a ghost group held at the first pose", Play, nullptr);
    host->command(mod, "paths", "Draw camera-occluded world paths on the mission clock", Paths, nullptr);
    host->command(mod, "stop", "Remove the ghost and release its chase camera", End, nullptr);
    return 0;
}

MML_EXPORT void mml_mod_unload(MmlMod *) { Stop(); }
