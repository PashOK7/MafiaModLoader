#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <float.h>
#include <memory>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "mml/mml.h"
#include "mml/game/game.h"
#include "json.hpp"
#include "fleet_rust.h"

namespace {
using json = nlohmann::json;
using Words = std::vector<uint32_t>;
const auto &exe = game::kExe12;
constexpr uintptr_t beforeTick = 0x41FA2A, afterTick = 0x41FA2F;
constexpr int previousVehicleSpeed = 0x5a0; // Tick saves +0x59c at 0x4E08E3.
constexpr uintptr_t gameTick = 0x5A51C0, lineQuery = 0x5C6B10;
constexpr uintptr_t carAudioCall = 0x41fe6f, enableVehicleSounds = 0x4cb780;
constexpr uintptr_t carShadowCall = 0x41feda, enableCarShadow = 0x429bb0;
constexpr int vehicleSoundsEnabled = 0x432, carShadowEnabled = 0x207c;
constexpr uintptr_t bodySites[] = {0x4E9048, 0x4E9369};
constexpr uintptr_t randomSites[] = {0x4E0E68, 0x4E0E9D, 0x4E0ED2, 0x4E1003, 0x4E1059, 0x4E1098};
constexpr int carCollider = 0x22c;
constexpr int missionShadows = 0xa4, missionParticles = 0xa8;
constexpr size_t maxCars = 512, maxTicks = 12000;
constexpr int adaptiveSteeringFlag = 2;
constexpr int previewTrackingFlag = (-2147483647 - 1);
const MmlHost *host;
MmlMod *owner;
std::vector<uint8_t> releaseState;
std::unordered_set<uintptr_t> spawned;
uintptr_t graphicsMission = 0;
std::array<uint32_t, 2> savedQuality{};

struct Controls {
    float gas, brake, steer, clutch;
    bool handbrake;
    int gear;
    float edgeSteer = 0.f, edgeSpeed = 0.f, routeIndex = 0.f;
    float edgeGasLimit = 1.f, edgeBrakeFloor = 0.f;
};
struct Draft {
    float speedOffset = 0.f, shiftOffset = 0.f;
    size_t parkingAt = 0, parkingHold = 0, finishAt = 0;
    size_t parkingTicks = 0, shiftTicks = 0;
    int targetGear = 0;
    bool parkingUsed = false;
};
struct PedalEdit {
    float start, end;
    float gas, brake;
    bool handbrake;
    float steerTrim = 0.f, clutch = -1.f;
    float lineBias = 0.f;
    int targetGear = -1;
    std::optional<size_t> gearTick;
    std::optional<bool> holdClutchOpen;
    std::optional<FleetStability> stability;
    std::optional<FleetBrakeRelease> brakeRelease;
    std::optional<FleetDrift> drift;
};
struct Launch {
    size_t holdTicks = 0, releaseTicks = 0;
    float holdClutch = 0.f, releaseClutch = 0.f, gas = 0.f;
};
struct PreviewObservation {
    size_t tick;
    FleetPreviewMemory memory;
    FleetPreviewDecision decision;
    std::array<uint32_t, 4> rng;
    std::array<float, 4> spinRamps;
    float previousSpeed;
};
struct RollingHandoff {
    float speed;
    std::vector<PedalEdit> edits;
    std::optional<FleetShiftModel> prefixShift;
};
struct ExitContinuation {
    std::vector<std::array<float, 5>> road;
    std::vector<std::array<float, 2>> edges;
    std::vector<PedalEdit> edits;
};
struct Lane {
    uintptr_t vehicle = 0;
    std::vector<std::array<float, 5>> sportRoad;
    std::vector<std::array<float, 2>> sportEdges;
    std::optional<float> searchTemperature;
    std::optional<RollingHandoff> handoff;
    std::vector<ExitContinuation> continuations;
    std::optional<size_t> chosenContinuation;
    std::array<uintptr_t, 4> wheels{};
    std::array<uint32_t, 4> rng{};
    std::array<uint32_t, 4> draws{};
    std::vector<Controls> commands;
    std::vector<PedalEdit> pedalEdits;
    std::vector<float> tickBrake;
    size_t firstBrakeTick = 0;
    Launch launch;
    size_t nextPedalEdit = 0;
    bool spatialPedals = false;
    float steeringTransition = 0.f;
    float lastRouteIndex = 0.f;
    unsigned previewMode = 0;
    size_t previewPolicy = 0;
    unsigned previewSlot = 0;
    size_t previewErrors = 0;
    FleetPreviewAction previewAction{};
    size_t previewUntil = 0;
    std::vector<PreviewObservation> previewLog;
    std::vector<Words> samples;
    std::vector<uint32_t> missionTicks;
    std::vector<unsigned> grass;
    std::vector<uint64_t> wheelMaterials;
    std::vector<Controls> applied;
    float offset = 0.f;
    size_t roadIndex = 0;
    unsigned grassThisTick = 0;
    uint64_t wheelMaterialsThisTick = 0;
    size_t tick = 0, bodyExclusions = 0, wheelExclusions = 0;
    size_t gearRefused = 0;
    Draft draft;
    FleetState feedback{};
};
std::vector<Lane> lanes;
std::vector<std::array<float, 5>> road;
std::vector<std::array<float, 2>> edges;
std::vector<std::array<float, 2>> wheelFootprint;
json rollingPrefix, rollingEntry;
std::optional<FleetShiftModel> shiftModel;
using PreviewHandle = std::unique_ptr<void, decltype(&mml_fleet_preview_drop)>;
PreviewHandle previewModel{nullptr, mml_fleet_preview_drop};
float previewStart = 0.f, previewEnd = 0.f;
unsigned previewEvery = 0;
bool adaptivePreview = false;
std::unordered_map<uintptr_t, size_t> vehicles;
std::unordered_map<uintptr_t, size_t> wheelIds;
std::vector<void *> groupOwners, mergedOwners;
std::unordered_set<void *> groupOwnerSet;
bool filterPair = false, wrongStep = false, primaryControls = false, secondaryControls = false;
uintptr_t mainAudioVehicle = 0;
std::optional<size_t> hudLane;
size_t hudFrames = 0;
std::vector<std::array<double, 6>> hudGates;
size_t hudNextGate = 0;
std::optional<size_t> hudLapStartGate;
std::optional<double> hudLapStartSeconds;
std::optional<double> hudTargetSeconds, hudFinishSeconds;
void *voiceCapture = nullptr;
uintptr_t executing = 0;
uint32_t missionTick = 0;
size_t pairContacts = 0;
std::chrono::steady_clock::time_point tickStart;
std::vector<double> nativeMilliseconds;
struct Exclusion {
    void **items;
    uint32_t count, third;
};

template <class T> T &at(uintptr_t pointer, int offset) {
    return *reinterpret_cast<T *>(pointer + offset);
}

Lane *laneFor(uintptr_t v) {
    const auto found = vehicles.find(v);
    return found == vehicles.end() ? nullptr : &lanes[found->second];
}

using FloatSetter = char(__thiscall *)(void *, float);
using BoolSetter = char(__thiscall *)(void *, bool);
using GearSetter = char(__thiscall *)(void *, int);
using PowerSetter = char(__thiscall *)(void *, float, bool);
using EngineSetter = char(__thiscall *)(void *, bool, bool);
using CollExclude = int(__thiscall *)(void *, void **, int, int);
using SetActorState = void *(__thiscall *)(void *, int);
using Line = void *(__thiscall *)(void *, const void *, const void *, void *, void *, uint32_t, uint32_t);
Line originalLine;
using WheelSolve = void (__thiscall *)(void *, const float *, float, const float *, char);
WheelSolve originalWheelSolve;

void wakeActors(MmlMidContext *, void *) {
    ++missionTick;
    tickStart = std::chrono::steady_clock::now();
    const auto mission = at<uintptr_t>(exe.missionPtr, 0);
    if (!mission) return;
    const auto scene = at<uintptr_t>(mission, game::kMissionScene);
    if (!scene) return;
    for (const auto &lane : lanes) {
        if (lane.tick >= lane.commands.size()) continue;
        const auto actor = lane.vehicle - exe.vehicle;
        if (at<int>(actor, 0x1c) == 1) {
            reinterpret_cast<SetActorState>(0x406DA0)(reinterpret_cast<void *>(actor), 0);
        }
        const auto frame = at<uintptr_t>(actor, game::kActorFrame);
        if (frame) at<uint32_t>(frame, 0x13c) = at<uint32_t>(scene, 0x13c);
        at<uint8_t>(actor, 0x5f) = 1;
    }
}

void clearLanes() {
    hudLane.reset();
    hudFrames = 0;
    hudGates.clear();
    hudNextGate = 0;
    hudLapStartGate.reset();
    hudLapStartSeconds.reset();
    hudTargetSeconds.reset();
    hudFinishSeconds.reset();
    lanes.clear();
    previewModel.reset();
    vehicles.clear();
    wheelIds.clear();
    groupOwners.clear();
    groupOwnerSet.clear();
    road.clear();
    edges.clear();
    wheelFootprint.clear();
    shiftModel.reset();
    mainAudioVehicle = 0;
    mml_fleet_audio_drop(voiceCapture);
    voiceCapture = nullptr;
    executing = 0;
    filterPair = false;
}

void restoreGraphics() {
    if (graphicsMission && graphicsMission == at<uintptr_t>(exe.missionPtr, 0)) {
        at<uint32_t>(graphicsMission, missionShadows) = savedQuality[0];
        at<uint32_t>(graphicsMission, missionParticles) = savedQuality[1];
    }
    graphicsMission = 0;
}

void missionClose(const MmlEvent *, void *) {
    restoreGraphics();
    clearLanes();
    rollingPrefix = nullptr;
    rollingEntry = nullptr;
    releaseState.clear();
    spawned.clear();
}

void fleetAudio(MmlMidContext *ctx, void *) {
    if (mainAudioVehicle && ctx->ecx != mainAudioVehicle && laneFor(ctx->ecx))
        at<uint32_t>(ctx->esp, 0) = 0;
}

void fleetShadow(MmlMidContext *ctx, void *) {
    if (graphicsMission && laneFor(ctx->ecx + exe.vehicle)) at<uint32_t>(ctx->esp, 0) = 0;
}

int pairCamera(MmlViewCamera *camera, void *) {
    if (lanes.size() < 2) return 0;
    const float *a = &at<float>(lanes[0].vehicle, exe.vehPos);
    const float *forward = &at<float>(lanes[0].vehicle, exe.vehAxes);
    const float length = std::hypot(forward[0], forward[2]);
    if (length < .1f) return 0;
    const float x = forward[0] / length, z = forward[2] / length;
    std::array<float, 3> lo = {a[0], a[1], a[2]}, hi = lo;
    for (const auto &lane : lanes) {
        const auto *p = &at<float>(lane.vehicle, exe.vehPos);
        for (size_t i = 0; i < lo.size(); ++i) {
            lo[i] = std::min(lo[i], p[i]);
            hi[i] = std::max(hi[i], p[i]);
        }
    }
    const float separation = std::hypot(hi[0] - lo[0], hi[2] - lo[2]);
    const float back = 7.f + .58f * separation, side = 8.f + .42f * separation;
    camera->world[12] = (lo[0] + hi[0]) * .5f - back * x + side * z;
    camera->world[13] = hi[1] + 3.4f + .20f * separation;
    camera->world[14] = (lo[2] + hi[2]) * .5f - back * z - side * x;
    camera->world[8] = back * x - side * z + .5f * x;
    camera->world[9] = -2.7f - .20f * separation;
    camera->world[10] = back * z + side * x + .5f * z;
    camera->world[4] = 0.f;
    camera->world[5] = 1.f;
    camera->world[6] = 0.f;
    camera->flags |= MML_VIEW_OWN_SECTOR;
    return 1;
}

float steeringLock(uintptr_t vehicle, float speed) {
    const float high = at<float>(vehicle, 0x60c);
    return high + (at<float>(vehicle, 0x608) - high) * std::max(0.f, 1.f - speed / at<float>(vehicle, 0x388));
}

constexpr int AutoGearAfterPedals = -3;

Controls sportControls(Lane &lane, Controls command) {
    const auto v = lane.vehicle;
    const auto *p = &at<float>(v, exe.vehPos);
    const auto *forward = &at<float>(v, exe.vehAxes);
    const auto *velocity = &at<float>(v, exe.vehVelocity);
    const float speed = at<float>(v, exe.vehSpeed);
    const float lock = steeringLock(v, speed);
    const FleetVehicle state{{p[0], p[2]}, {forward[0], forward[2]}, {velocity[0], velocity[2]},
                             speed, at<float>(v, exe.vehTurn + 4), at<float>(v, exe.vehSteer), lock,
                             at<float>(v, exe.vehRps), at<float>(v, exe.vehGear + 0x7c),
                             at<int>(v, exe.vehGear), at<int>(v, exe.vehGear - 4)};
    FleetCommand result{};
    const auto &profile = lane.sportRoad.empty() ? road : lane.sportRoad;
    const auto &bounds = lane.sportRoad.empty() ? edges : lane.sportEdges;
    mml_fleet_feedback(profile.data(), bounds.data(), profile.size(), wheelFootprint.data(), &state, &lane.feedback, &result,
                       lane.handoff && lane.handoff->prefixShift ? &*lane.handoff->prefixShift
                           : shiftModel ? &*shiftModel : nullptr, secondaryControls);
    return {result.gas, result.brake, result.steer, result.clutch, false,
            result.gear == -2 || (result.gear == AutoGearAfterPedals && command.gear != -2) ? command.gear : result.gear,
            result.edgeSteer, result.edgeSpeed, result.routeIndex,
            result.edgeGasLimit, result.edgeBrakeFloor};
}

Controls followRoad(Lane &lane, Controls command) {
    if (road.empty()) return command;
    if (!edges.empty()) return sportControls(lane, command);
    const auto v = lane.vehicle;
    const auto *p = &at<float>(v, exe.vehPos);
    const auto *right = &at<float>(v, exe.vehAxes + 12);
    const float speed = at<float>(v, exe.vehSpeed);
    const auto distance = [&](size_t i) {
        const auto &r = road[i];
        const float dx = r[0] - p[0], dz = r[1] - p[2];
        return dx * dx + dz * dz;
    };
    while (lane.roadIndex + 1 < road.size() && distance(lane.roadIndex + 1) <= distance(lane.roadIndex))
        ++lane.roadIndex;
    const auto ahead = std::min(lane.roadIndex + static_cast<size_t>(std::max(3.f, .20f * speed)), road.size() - 1);
    const auto &target = road[ahead];
    const float dx = target[0] + lane.offset * target[2] - p[0];
    const float dz = target[1] + lane.offset * target[3] - p[2];
    const float lock = at<float>(v, 0x60c) + (at<float>(v, 0x608) - at<float>(v, 0x60c)) *
                       std::max(0.f, 1.f - speed / at<float>(v, 0x388));
    const float angle = std::atan(8.5f * (dx * right[0] + dz * right[2]) / std::max(1.f, dx * dx + dz * dz));
    command.steer = std::clamp(angle / lock, -1.f, 1.f);
    float cap = target[4] + lane.draft.speedOffset;
    float propulsion = std::max(cap, road[lane.roadIndex][4] + lane.draft.speedOffset);
    auto &draft = lane.draft;
    if (draft.finishAt) {
        const auto &finish = road[draft.finishAt];
        const float pastFinish = (p[2] - finish[1]) * finish[2] - (p[0] - finish[0]) * finish[3];
        if (lane.roadIndex + 1 >= draft.finishAt && pastFinish > 0.5f) cap = propulsion = 0.f;
    }
    command.gas = std::clamp((propulsion - speed) * .45f, 0.f, 1.f);
    command.brake = std::clamp((speed - cap - .3f) * .40f, 0.f, .65f);
    if (!draft.finishAt) return command;

    const int gear = at<int>(v, exe.vehGear), current = at<int>(v, exe.vehGear - 4);
    const float rps = at<float>(v, exe.vehRps);
    if (!draft.shiftTicks && gear == current) {
        if (gear == 1 && speed > 11.f && rps > 68.f + draft.shiftOffset) draft.targetGear = 2;
        if (gear == 2 && speed > 23.f && rps > 68.f + draft.shiftOffset) draft.targetGear = 3;
        if (gear == 3 && speed < 15.f && cap > 4.f) draft.targetGear = 2;
        if (gear == 2 && speed < 6.f && cap > 4.f) draft.targetGear = 1;
        if (draft.targetGear) draft.shiftTicks = 8;
    }
    if (draft.shiftTicks) {
        if (draft.shiftTicks >= 5) {
            command.clutch = 1.f;
            command.gas *= .15f;
            if (draft.shiftTicks <= 7) command.gear = draft.targetGear;
        } else {
            command.clutch = .2f * draft.shiftTicks;
        }
        if (!--draft.shiftTicks) draft.targetGear = 0;
    }
    if (!draft.parkingUsed && lane.roadIndex >= draft.parkingAt && speed < 23.f) {
        draft.parkingUsed = true;
        draft.parkingTicks = draft.parkingHold;
    }
    if (draft.parkingTicks) {
        command.handbrake = true;
        command.clutch = 1.f;
        --draft.parkingTicks;
    }
    return command;
}

float steeringValue(const Lane &lane, float phase, float PedalEdit::* field) {
    const auto &edits = lane.pedalEdits;
    const size_t index = lane.nextPedalEdit;
    if (index >= edits.size() || phase < edits[index].start) return 0.f;
    const auto &edit = edits[index];
    const auto value = [field](const PedalEdit &row) {
        return field == &PedalEdit::steerTrim && row.gas < 0.f ? 0.f : row.*field;
    };
    const float current = value(edit);
    const auto tickOnly = [](const PedalEdit &row) { return row.gearTick || row.targetGear == 0; };
    const auto gap = [&tickOnly](const PedalEdit &row) {
        return tickOnly(row) && row.gas < 0.f && row.lineBias == 0.f && !row.stability && !row.brakeRelease && !row.drift;
    };
    if (lane.steeringTransition == 0.f || gap(edit)) return current;
    const auto follows = [&tickOnly, &gap](const PedalEdit &a, const PedalEdit &b) {
        const bool sameStability = (!a.stability && !b.stability) || (a.stability && b.stability
            && a.stability->onsetDeg == b.stability->onsetDeg && a.stability->fullDeg == b.stability->fullDeg
            && a.stability->steering == b.stability->steering && a.stability->throttleCut == b.stability->throttleCut);
        const bool sameBrake = (!a.brakeRelease && !b.brakeRelease) || (a.brakeRelease && b.brakeRelease
            && a.brakeRelease->releaseSpeed == b.brakeRelease->releaseSpeed
            && a.brakeRelease->fullSpeed == b.brakeRelease->fullSpeed
            && a.brakeRelease->pressure == b.brakeRelease->pressure
            && a.brakeRelease->gripReserve == b.brakeRelease->gripReserve);
        return a.end == b.start && (tickOnly(a) || tickOnly(b)) && !gap(a) && !gap(b) && sameStability && sameBrake && a.drift == b.drift
            && a.gas == b.gas && a.brake == b.brake && a.steerTrim == b.steerTrim && a.clutch == b.clutch
            && a.lineBias == b.lineBias && a.handbrake == b.handbrake;
    };
    size_t first = index, last = index;
    while (first && follows(edits[first - 1], edits[first])) --first;
    while (last + 1 < edits.size() && follows(edits[last], edits[last + 1])) ++last;
    const float start = edits[first].start, end = edits[last].end;
    const float previous = first && edits[first - 1].end == start && !gap(edits[first - 1]) ? value(edits[first - 1]) : -current;
    const float next = last + 1 < edits.size() && edits[last + 1].start == end && !gap(edits[last + 1]) ? value(edits[last + 1]) : -current;
    return mml_fleet_steering_transition(phase, start, end, lane.steeringTransition, previous, current, next);
}

void updatePreview(Lane &lane) {
    if (lane.tick < lane.previewUntil) return;
    if (lane.previewUntil) {
        lane.previewAction = {};
        lane.previewUntil = 0;
    }
    if (!lane.previewMode || !previewModel || lane.lastRouteIndex < previewStart || lane.lastRouteIndex >= previewEnd) {
        lane.previewAction = {};
        return;
    }
    const bool submit = lane.tick % previewEvery == lane.previewSlot;
    if (!submit && !adaptivePreview) return;
    lane.previewAction = {};
    if (lane.samples.size() != lane.tick + 1 || lane.samples.back().size() != 171) {
        ++lane.previewErrors;
        return;
    }
    const FleetPreviewMemory memory{lane.lastRouteIndex, 0.f, lane.feedback.pedal,
        lane.applied.empty() ? 0.f : lane.applied.back().brake,
        static_cast<uint32_t>(lane.feedback.index), static_cast<uint32_t>(lane.nextPedalEdit),
        static_cast<uint32_t>(lane.tick)};
    FleetPreviewDecision result{};
    std::array<float, 4> spinRamps{};
    for (size_t i = 0; i < lane.wheels.size(); ++i)
        spinRamps[i] = at<float>(lane.wheels[i], 0xc8);
    const float previousSpeed = at<float>(lane.vehicle, previousVehicleSpeed);
    const auto status = mml_fleet_preview_step(previewModel.get(), static_cast<size_t>(&lane - lanes.data()),
        lane.previewPolicy, lane.samples.back().data(), lane.rng.data(), spinRamps.data(), previousSpeed, &memory, &result, submit,
        static_cast<uint32_t>(lane.tick));
    if (status == 2) return;
    if (!status) {
        ++lane.previewErrors;
        return;
    }
    lane.previewLog.push_back({lane.tick, memory, result, lane.rng, spinRamps, previousSpeed});
    if (lane.previewMode == 2) {
        lane.previewAction = result.action;
        if (result.action.holdTicks) lane.previewUntil = lane.tick + result.action.holdTicks;
    }
}

FleetBrakeContact brakeContact(uintptr_t wheel) {
    const auto flags = at<uint32_t>(wheel, 0x120);
    const float load = at<float>(wheel, 0x90);
    if (!(flags & 8) || !(load > 0.f) || (flags & 0x80000000u)) return {};
    const auto kind = at<int32_t>(wheel, 0xac);
    uintptr_t coefficients = wheel + 0xb8;
    int longitudinal = 0x1c, spinLoss = 0x18;
    if (kind > 0) {
        // The calibrated 1.2 material lookup uses the row selected by DoWheelsCollision.
        const auto row = at<int32_t>(wheel, 0xb0);
        if (row < 0) return {};
        const auto tables = at<uintptr_t>(0x63d9c8, 0);
        const auto table = at<uintptr_t>(tables, 40 * kind + 0x24);
        const auto first = at<uintptr_t>(table, 4), end = at<uintptr_t>(table, 8);
        if (end < first || static_cast<size_t>(row) >= (end - first) / 92) return {};
        coefficients = first + 92 * row + 4;
        longitudinal = 0x14;
    }
    const float loss = flags & 0x80 ? at<float>(coefficients, spinLoss) * at<float>(wheel, 0xc8) : 0.f;
    const float grip = at<float>(coefficients, longitudinal) - loss;
    const float scale = flags & 0x120 ? at<float>(coefficients, 8) : 1.f;
    return {at<std::array<float, 3>>(wheel, 0x4c), at<std::array<float, 3>>(wheel, 0x58),
        std::min(at<float>(coefficients, 0), (grip * load) * scale), at<float>(wheel, 0x118),
        at<float>(coefficients, 4)};
}

void before(MmlMidContext *ctx, void *) {
    Lane *lane = laneFor(ctx->ecx);
    if (!lane || lane->tick >= lane->commands.size()) return;
    if (at<uint32_t>(ctx->esp, 0) != 16) {
        wrongStep = true;
        return;
    }
    executing = lane->vehicle;
    lane->grassThisTick = 0;
    lane->wheelMaterialsThisTick = 0;
    if (primaryControls || secondaryControls) {
        at<uint8_t>(executing, 0x4cc) = 0;
        for (int flag = 0x4a8; flag <= 0x4ab; ++flag) at<uint8_t>(executing, flag) = secondaryControls ? 1 : 0;
    }
    if (lane->handoff && lane->tick != 0 && lane->samples.size() == lane->tick + 1) {
        const auto &words = lane->samples.back();
        const float speed = std::bit_cast<float>(words[21]);
        const float prior = std::bit_cast<float>(lane->samples[lane->tick - 1][21]);
        if (prior < lane->handoff->speed && speed >= lane->handoff->speed) {
            std::array<float, 4> spinRamps{};
            for (size_t i = 0; i < spinRamps.size(); ++i) spinRamps[i] = at<float>(lane->wheels[i], 0xc8);
            rollingEntry = {{"tick", lane->tick}, {"speed_m_s", speed}, {"words", words}, {"rng", lane->rng},
                {"wheel_spin_ramps", spinRamps}, {"previous_speed", at<float>(lane->vehicle, previousVehicleSpeed)},
                {"phase", lane->lastRouteIndex}, {"pedal", lane->feedback.pedal}, {"station", lane->feedback.index},
                {"previous_brake", lane->applied.back().brake}, {"vehicle", lane->vehicle}};
            lane->sportRoad.clear();
            lane->sportEdges.clear();
            lane->feedback.finish = lane->draft.finishAt;
            lane->pedalEdits = std::move(lane->handoff->edits);
            lane->nextPedalEdit = 0;
            lane->handoff.reset();
        }
    }
    if (lane->previewMode) updatePreview(*lane);
    if (lane->spatialPedals) {
        while (lane->nextPedalEdit < lane->pedalEdits.size() && lane->lastRouteIndex >= lane->pedalEdits[lane->nextPedalEdit].end)
            ++lane->nextPedalEdit;
        lane->feedback.lineBias = steeringValue(*lane, lane->lastRouteIndex, &PedalEdit::lineBias);
        if (lane->previewMode == 2)
            lane->feedback.lineBias = std::clamp(lane->feedback.lineBias + lane->previewAction.lineBias, -1.f, 1.f);
    }
    auto command = followRoad(*lane, lane->commands[lane->tick]);
    lane->lastRouteIndex = command.routeIndex;
    const float phase = lane->spatialPedals ? command.routeIndex : static_cast<float>(lane->tick);
    while (lane->nextPedalEdit < lane->pedalEdits.size() && phase >= lane->pedalEdits[lane->nextPedalEdit].end)
        ++lane->nextPedalEdit;
    if (lane->nextPedalEdit < lane->pedalEdits.size()) {
        const auto &edit = lane->pedalEdits[lane->nextPedalEdit];
        if (phase >= edit.start) {
            command.steer = std::clamp(command.steer + steeringValue(*lane, phase, &PedalEdit::steerTrim), -1.f, 1.f);
            if (edit.gas >= 0.f) {
                command.gas = edit.gas;
                command.brake = edit.brake;
                command.handbrake = edit.handbrake;
                if (edit.clutch >= 0.f) command.clutch = edit.clutch;
            }
            if (edit.drift || edit.stability) {
                const auto *forward = &at<float>(executing, exe.vehAxes);
                const auto *velocity = &at<float>(executing, exe.vehVelocity);
                const float lock = steeringLock(executing, at<float>(executing, exe.vehSpeed));
                if (edit.drift) {
                    const auto &profile = lane->sportRoad.empty() ? road : lane->sportRoad;
                    command.steer = mml_fleet_drift_steering(&*edit.drift, profile.data(), profile.size(), phase, forward[0], forward[2], velocity[0], velocity[2],
                        at<float>(executing, exe.vehTurn + sizeof(float)), lock, command.steer);
                } else {
                    mml_fleet_stability(&*edit.stability, forward[0], forward[2], velocity[0], velocity[2], lock, &command.steer, &command.gas);
                }
            }
            if (edit.brakeRelease) {
                command.brake = mml_fleet_brake_release(*edit.brakeRelease, at<float>(executing, exe.vehSpeed));
                if (command.brake > 0.f && edit.brakeRelease->gripReserve > 0.f) {
                    std::array<FleetBrakeContact, 4> contacts;
                    std::transform(lane->wheels.begin(), lane->wheels.end(), contacts.begin(), brakeContact);
                    command.brake = mml_fleet_contact_brake(command.brake, edit.brakeRelease->gripReserve, &contacts);
                }
            }
            if (edit.targetGear >= 0) {
                const auto target = lane->tick >= edit.gearTick.value_or(0) ? static_cast<uint32_t>(edit.targetGear) : 0u;
                const int selected = at<int>(executing, exe.vehGear), effective = at<int>(executing, exe.vehGear - 4);
                const float rps = at<float>(executing, exe.vehRps), clutch = at<float>(executing, exe.vehGear + 0x7c);
                if (edit.holdClutchOpen) {
                    const FleetVehicle car{{}, {}, {}, at<float>(executing, exe.vehSpeed), 0.f, 0.f, 0.f,
                                            rps, clutch, selected, effective};
                    command.gear = mml_fleet_clutch_downshift(&*shiftModel, target, *edit.holdClutchOpen,
                        &car, lane->tick, &command.gas, &command.brake, &command.clutch);
                } else if (lane->tick >= shiftModel->gearUnlockTicks[target]) {
                    command.gear = mml_fleet_scheduled_gear(&*shiftModel, target, selected, effective, rps, clutch);
                }
            }
        }
    }
    const Launch &launch = lane->launch;
    if (lane->tick < launch.holdTicks + launch.releaseTicks) {
        command.clutch = lane->tick < launch.holdTicks ? launch.holdClutch : launch.releaseClutch;
        command.gas = launch.gas;
        command.brake = 0.f;
        command.handbrake = false;
    }
    if (lane->previewMode == 2) {
        const auto &action = lane->previewAction;
        command.steer = std::clamp(command.steer + action.steer, -1.f, 1.f);
        command.gas = std::clamp(command.gas - action.lift, 0.f, 1.f);
        command.brake = std::clamp(command.brake + action.brake, 0.f, 1.f);
        command.clutch = std::clamp(command.clutch + action.clutch, 0.f, 1.f);
        command.handbrake = (command.handbrake || action.handbrake) && !action.releaseHandbrake;
        if (shiftModel && action.gear && action.gear <= shiftModel->gearCount
            && lane->tick >= shiftModel->gearUnlockTicks[action.gear]) {
            command.gear = mml_fleet_scheduled_gear(&*shiftModel, action.gear,
                at<int>(executing, exe.vehGear), at<int>(executing, exe.vehGear - 4),
                at<float>(executing, exe.vehRps), at<float>(executing, exe.vehGear + 0x7c));
        }
    }
    if (lane->tick >= lane->firstBrakeTick) {
        const auto brakeIndex = lane->tick - lane->firstBrakeTick;
        if (brakeIndex < lane->tickBrake.size()) command.brake = lane->tickBrake[brakeIndex];
    }
    const float limitedGas = std::min(command.gas, command.edgeGasLimit);
    const float guardedBrake = std::max(command.brake, command.edgeBrakeFloor);
    command.edgeSpeed = std::max({command.edgeSpeed, command.gas - limitedGas, guardedBrake - command.brake});
    command.gas = limitedGas;
    command.brake = guardedBrake;
    if (command.gear == AutoGearAfterPedals) {
        const auto *model = lane->handoff && lane->handoff->prefixShift ? &*lane->handoff->prefixShift
            : shiftModel ? &*shiftModel : nullptr;
        command.gear = mml_fleet_physical_gear(model, at<float>(executing, exe.vehSpeed),
            at<float>(executing, exe.vehRps), at<float>(executing, exe.vehGear + 0x7c),
            at<int>(executing, exe.vehGear), at<int>(executing, exe.vehGear - 4), lane->tick,
            command.gas, command.brake, command.handbrake);
    }
    if (secondaryControls && !edges.empty())
        command.steer = mml_fleet_analog_steer(command.steer, at<float>(executing, 0x198));
    if (shiftModel && command.gear > 0 && static_cast<size_t>(command.gear) <= shiftModel->gearCount
        && lane->tick < shiftModel->gearUnlockTicks[command.gear])
        command.gear = -2;
    lane->applied.push_back(command);
    void *v = reinterpret_cast<void *>(executing);
    const unsigned fpu = _control87(0, 0);
    _control87(_PC_24, _MCW_PC);
    if (lane->tick == 0) {
        reinterpret_cast<EngineSetter>(0x4CB5B0)(v, true, true);
    }
    const auto setPower = reinterpret_cast<PowerSetter>(0x4CB130);
    const auto setBrake = reinterpret_cast<FloatSetter>(0x4CB2D0);
    const int driveMode = at<int>(executing, 0xb8);
    const bool directPedals = at<uint8_t>(executing, 0x4cc) == 0;
    const bool independentSetters = (driveMode == 0 || driveMode == 2)
        && (directPedals || at<int>(executing, exe.vehGear - 4) >= 0);
    if (independentSetters && command.gas > 0.f && command.brake > 0.f) {
        // SetBrake clears power. Direct SetPower preserves the brake in both gears.
        setBrake(v, command.brake);
        setPower(v, command.gas, true);
    } else {
        setPower(v, command.gas, true);
        setBrake(v, command.brake);
    }
    reinterpret_cast<FloatSetter>(0x4CB4D0)(v, command.steer);
    reinterpret_cast<FloatSetter>(0x4CB460)(v, 1.f - command.clutch);
    reinterpret_cast<BoolSetter>(0x4CB710)(v, command.handbrake);
    if (command.gear != -2 && !reinterpret_cast<GearSetter>(0x4CB070)(v, command.gear)) ++lane->gearRefused;
    _control87(fpu, _MCW_PC);
}

void append(Words &words, uintptr_t address, size_t count) {
    const size_t first = words.size();
    words.resize(first + count);
    std::memcpy(words.data() + first, reinterpret_cast<const void *>(address), count * sizeof(uint32_t));
}

Words sample(const Lane &lane) {
    const uintptr_t v = lane.vehicle;
    Words words;
    words.reserve(182);
    for (int offset : {exe.vehPos, exe.vehVelocity, exe.vehTurn, exe.vehCentre}) append(words, v + offset, 3);
    append(words, v + exe.vehAxes, 9);
    for (int offset : {exe.vehSpeed, exe.vehRps, exe.vehSteer, exe.vehSteerWanted, exe.vehicleStepTime,
                       exe.vehGear, exe.vehGear - 4, exe.vehGear + 0x7c, exe.vehGear + 0x6c,
                       exe.vehGear + 0x88, exe.vehFuel, exe.vehEngineHealth, 0x5b8, 0x434})
        append(words, v + offset, 1);
    for (uintptr_t w : lane.wheels) {
        append(words, w + 0x1c, 18);
        append(words, w + 0x70, 3);
        append(words, w + 0x90, 2);
        append(words, w + 0xb4, 1);
        append(words, w + 0x120, 1);
        append(words, w + 0x1b8, 5);
        const auto frame = at<uintptr_t>(w, game::kWheelFrame);
        append(words, frame + game::kFrameRot, 4);
    }
    return words;
}

void after(MmlMidContext *ctx, void *) {
    if (!executing || ctx->esi + exe.vehicle != executing) return;
    Lane &lane = *laneFor(executing);
    lane.missionTicks.push_back(missionTick);
    ++lane.tick;
    executing = 0;
}

void endTick(const MmlEvent *, void *) {
    if (lanes.empty()) return;
    nativeMilliseconds.push_back(std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - tickStart).count());
    for (auto &lane : lanes) {
        if (lane.vehicle && lane.samples.size() == lane.tick) {
            lane.samples.push_back(sample(lane));
            lane.grass.push_back(lane.grassThisTick);
            lane.wheelMaterials.push_back(lane.wheelMaterialsThisTick);
        }
    }
    if (hudLane && hudNextGate < hudGates.size()) {
        const auto &lane = lanes[*hudLane];
        if (lane.tick && lane.samples.size() == lane.tick + 1) {
            const auto &before = lane.samples[lane.tick - 1];
            const auto &after = lane.samples[lane.tick];
            const auto fraction = mml_fleet_gate_crossing(&hudGates[hudNextGate], std::bit_cast<float>(before[0]),
                std::bit_cast<float>(before[2]), std::bit_cast<float>(after[0]), std::bit_cast<float>(after[2]));
            if (fraction >= 0.) {
                const double crossing = (lane.tick - 1 + fraction) * .016;
                if (hudLapStartGate == hudNextGate) hudLapStartSeconds = crossing;
                if (++hudNextGate == hudGates.size())
                    hudFinishSeconds = crossing - hudLapStartSeconds.value_or(0.);
            }
        }
    }
    if (voiceCapture && mainAudioVehicle) mml_fleet_audio_tick(voiceCapture, mainAudioVehicle);
}

void drawRaceHud(const MmlEvent *, void *) {
    if (!hudLane || *hudLane >= lanes.size()) return;
    const auto &lane = lanes[*hudLane];
    if (lane.samples.empty()) return;
    ++hudFrames;
    const auto &sampled = lane.samples.back();
    const auto measured = [&](size_t word) { return std::bit_cast<float>(sampled[word]); };
    const auto command = lane.applied.empty() ? Controls{} : lane.applied.back();
    constexpr uint32_t white = 0xFFF0F4F8, dark = 0xE818222D, track = 0xFF50616D;
    constexpr uint32_t throttle = 0xFF63F2B5, brake = 0xFFFFAE57, clutch = 0xFF65B9FF, parking = 0xFFFF587D;
    const auto text = [&](float x, float y, float size, const char *label) {
        host->draw_text(owner, x, y, size, white, MML_FONT_SMALL, MML_DRAW_LEFT, label);
    };
    const auto bar = [&](float x, float y, const char *label, float value, uint32_t color) {
        text(x, y, 11.f, label);
        host->draw_rect(owner, x + 94.f, y + 4.f, 92.f, 5.f, track, 1);
        if (value > 0.f) host->draw_rect(owner, x + 94.f, y + 4.f, 92.f * std::min(1.f, value), 5.f, color, 1);
    };
    host->draw_rect(owner, 16.f, 465.f, 768.f, 118.f, dark, 1);
    char caption[80];
    if (!hudLapStartGate) std::snprintf(caption, sizeof caption, "Elapsed %.3f s", lane.tick * .016);
    else if (!hudLapStartSeconds) std::snprintf(caption, sizeof caption, "Run-up");
    else std::snprintf(caption, sizeof caption, "Lap %.3f s",
                       hudFinishSeconds.value_or(lane.tick * .016 - *hudLapStartSeconds));
    text(29.f, 472.f, 13.f, caption);
    if (hudTargetSeconds) std::snprintf(caption, sizeof caption, "Target %.3f s", *hudTargetSeconds);
    else std::snprintf(caption, sizeof caption, "Target --");
    text(355.f, 472.f, 13.f, caption);
    if (hudFinishSeconds) std::snprintf(caption, sizeof caption, "Finish %.3f s", *hudFinishSeconds);
    else std::snprintf(caption, sizeof caption, "Finish --");
    text(564.f, 472.f, 13.f, caption);
    std::snprintf(caption, sizeof caption, "%.1f km/h", measured(21) * 3.6f);
    text(28.f, 495.f, 25.f, caption);
    std::snprintf(caption, sizeof caption, "%.0f RPM", measured(22) * 60.f);
    text(29.f, 527.f, 16.f, caption);
    const auto selected = static_cast<int32_t>(sampled[26]), effective = static_cast<int32_t>(sampled[27]);
    if (selected == effective) std::snprintf(caption, sizeof caption, "Gear %d", effective);
    else std::snprintf(caption, sizeof caption, "Gear %d > %d", effective, selected);
    text(29.f, 550.f, 13.f, caption);
    bar(147.f, 503.f, "Throttle", command.gas, throttle);
    bar(147.f, 525.f, "Brake", command.brake, brake);
    bar(147.f, 547.f, "Clutch pedal", command.clutch, clutch);
    if (lane.searchTemperature) {
        std::snprintf(caption, sizeof caption, "Search T %.2f", *lane.searchTemperature);
        text(355.f, 502.f, 13.f, caption);
    }
    const float force = at<float>(lane.vehicle, 0x3b0);
    bar(355.f, 525.f, "Handbrake force", force > 0.f ? measured(34) / force : 0.f, parking);
    const float steering = measured(23);
    std::snprintf(caption, sizeof caption, "Wheels %.1f deg %s", std::abs(steering) * 57.2957795f,
                  steering > 0.f ? "right" : steering < 0.f ? "left" : "");
    text(564.f, 503.f, 13.f, caption);
    constexpr float centre = 666.f, half = 96.f;
    host->draw_rect(owner, centre - half, 532.f, 2.f * half, 5.f, track, 1);
    const float lock = steeringLock(lane.vehicle, measured(21));
    const float wheelX = centre + half * (lock > 0.f ? std::clamp(steering / lock, -1.f, 1.f) : 0.f);
    const float commandX = centre + half * std::clamp(command.steer, -1.f, 1.f);
    host->draw_rect(owner, wheelX - 2.f, 529.f, 4.f, 11.f, clutch, 1);
    host->draw_rect(owner, commandX - 1.f, 523.f, 2.f, 8.f, white, 1);
    text(564.f, 550.f, 11.f, "Left");
    text(621.f, 550.f, 11.f, "Steering command");
    text(741.f, 550.f, 11.f, "Right");
}

void __fastcall wheelSolve(void *vehicle, void *, const float *up, float dt, const float *down, char flags) {
    originalWheelSolve(vehicle, up, dt, down, flags);
    if (reinterpret_cast<uintptr_t>(vehicle) != executing || !executing) return;
    auto &lane = *laneFor(executing);
    for (size_t w = 0; w < lane.wheels.size(); ++w) {
        const auto wheel = lane.wheels[w];
        if (!(at<uint32_t>(wheel, game::kWheelFlags) & game::kWheelOnGround)) continue;
        const auto material = at<uint32_t>(wheel, 0xb4);
        if (material == 5) lane.grassThisTick |= 1u << w;
        if (at<float>(wheel, 0x90) > 0.f)
            lane.wheelMaterialsThisTick |= uint64_t{1} << std::min(material, 63u);
    }
}

void crashEvent(const MmlEvent *event, void *) {
    if (event->actor && event->other && laneFor(reinterpret_cast<uintptr_t>(event->actor) + exe.vehicle) &&
        laneFor(reinterpret_cast<uintptr_t>(event->other) + exe.vehicle)) ++pairContacts;
}

uintptr_t collision() { return 0x647f48; }
Exclusion readOwners() {
    const auto c = collision();
    return {at<void **>(c, 0x2b8), at<uint32_t>(c, 0x2bc), at<uint32_t>(c, 0x2b0)};
}
void setOwners(void **items, uint32_t count, uint32_t third) {
    reinterpret_cast<CollExclude>(0x5C3D60)(reinterpret_cast<void *>(collision()), items, count, third);
}

bool excludePeer(uintptr_t current, Exclusion old) {
    if (!filterPair || !executing || executing != current) return false;
    if (!old.items || !old.count || old.items == groupOwners.data() ||
        (old.count == 1 && groupOwnerSet.contains(old.items[0]))) {
        setOwners(groupOwners.data(), static_cast<uint32_t>(groupOwners.size()), old.third);
        return true;
    }
    if (old.items == mergedOwners.data()) return true;
    mergedOwners.assign(groupOwners.begin(), groupOwners.end());
    for (size_t i = 0; i < old.count; ++i)
        if (!groupOwnerSet.contains(old.items[i])) mergedOwners.push_back(old.items[i]);
    setOwners(mergedOwners.data(), static_cast<uint32_t>(mergedOwners.size()), old.third);
    return true;
}
void body(MmlMidContext *ctx, void *) {
    if (excludePeer(ctx->ebp, readOwners())) ++laneFor(ctx->ebp)->bodyExclusions;
}
void *__fastcall wheelLine(void *self, void *, const void *from, const void *delta, void *hit, void *normal,
                           uint32_t moving, uint32_t stat) {
    if (!filterPair || !executing || reinterpret_cast<uintptr_t>(self) != collision())
        return originalLine(self, from, delta, hit, normal, moving, stat);
    const auto saved = readOwners();
    const bool changed = excludePeer(executing, saved);
    if (changed) ++laneFor(executing)->wheelExclusions;
    auto *result = originalLine(self, from, delta, hit, normal, moving, stat);
    if (changed) setOwners(saved.items, saved.count, saved.third);
    return result;
}

void roughness(MmlMidContext *ctx, void *) {
    // This draw can come from the actor's Update after the physics call.
    const auto found = wheelIds.find(ctx->esi);
    if (found == wheelIds.end()) return;
    auto &lane = lanes[found->second / 4];
    const size_t index = found->second % 4;
    auto &state = lane.rng[index];
    state = state * 0x343fdu + 0x269ec3u;
    ctx->eax = (state >> 16) & 0x7fffu;
    ++lane.draws[index];
}

void response(MmlReply *reply, const json &data) {
    const auto serialized = data.dump();
    host->reply_append(reply, serialized.data(), serialized.size());
}

std::vector<Controls> readCommands(const json &rows) {
    std::vector<Controls> result;
    for (const auto &row : rows) {
        const auto count = row.value("ticks", 1u);
        if (!count || count > maxTicks - result.size()) throw std::runtime_error("command length exceeds lab limit");
        Controls entry{row.at("gas"), row.value("brake", 0.f), row.value("steer", 0.f), row.value("clutch", 0.f),
                       row.value("handbrake", false), row.value("gear", -2)};
        result.push_back(entry);
        entry.gear = -2;
        result.insert(result.end(), count - 1, entry);
    }
    return result;
}

int arm(const char *args, MmlReply *reply, void *) {
    try {
        const auto input = json::parse(args);
        const auto &cars = input.at("cars");
        if (!cars.is_array() || cars.empty() || cars.size() > maxCars) throw std::runtime_error("invalid lab fleet size");
        const bool rolling = !rollingPrefix.is_null() && input.value("race_hud", false);
        if (rolling && cars.size() != 1) throw std::runtime_error("rolling handoff requires one driven car");
        const auto common = readCommands(input.value("common", json::array()));
        auto path = input.value("road", std::vector<std::array<float, 5>>{});
        auto bounds = input.value("edges", std::vector<std::array<float, 2>>{});
        auto wheels = input.value("wheel_footprint", std::vector<std::array<float, 2>>{});
        const bool rawControls = input.value("raw_controls", false);
        const bool adaptiveSteering = input.value("adaptive_steering", false);
        const bool previewTracking = input.value("preview_tracking", false);
        const auto adaptiveSteeringFrom = input.value("adaptive_steering_from", 0u);
        if ((adaptiveSteering || previewTracking) && (rawControls || bounds.empty() || !input.value("secondary_controls", false)))
            throw std::runtime_error("configured steering needs the native secondary controls");
        if (adaptiveSteeringFrom && (!adaptiveSteering || adaptiveSteeringFrom >= path.size()))
            throw std::runtime_error("adaptive steering starts outside the native route");
        const int steeringFlags = (rawControls ? 1 : 0)
            | (adaptiveSteering ? mml_fleet_adaptive_steering_flags(adaptiveSteeringFrom) : 0)
            | (previewTracking ? previewTrackingFlag : 0);
        PreviewHandle pendingPreview{nullptr, mml_fleet_preview_drop};
        const auto cadence = input.value("preview_every", 8u);
        const auto previewRange = input.value("preview_range", std::array<float, 2>{});
        const bool adaptive = input.contains("preview_model") && input.at("preview_model").value("adaptive_search", false);
        if (input.contains("preview_model")) {
            const auto &configuration = input.at("preview_model");
            const auto encoded = configuration.dump();
            if (rawControls || !input.value("secondary_controls", false) || cadence == 0 || cadence > 64
                || configuration.value("recovery_recheck_ticks", cadence) != cadence
                || !(0.f <= previewRange[0] && previewRange[0] < previewRange[1] && previewRange[1] < path.size()))
                throw std::runtime_error("invalid live preview range or cadence");
            pendingPreview.reset(mml_fleet_preview_new(reinterpret_cast<const uint8_t *>(encoded.data()), encoded.size()));
            if (!pendingPreview) throw std::runtime_error("invalid live preview model");
        }
        std::optional<FleetShiftModel> model;
        if (input.contains("shift_model") && !input["shift_model"].is_null()) {
            const auto &values = input.at("shift_model");
            model = FleetShiftModel{
                values.at("power"), values.at("curve"), values.at("ratios"), values.at("mass_radius"),
                values.at("rolling"), values.at("aero"), values.at("gear_count"),
                values.value("gear_unlock_ticks", std::array<uint32_t, 8>{}),
                {},
            };
            if (values.contains("longitudinal")) {
                const auto &motion = values.at("longitudinal");
                model->longitudinal = FleetLongitudinalModel{
                    motion.at("wheels"), motion.at("service_ramp"), motion.value("energy_preview", false)
                };
                if (!std::isfinite(model->longitudinal.serviceRamp) || model->longitudinal.serviceRamp < 0.f)
                    throw std::runtime_error("invalid longitudinal brake ramp");
                if (model->longitudinal.serviceRamp > 0.f) {
                    bool brakingWheel = false;
                    for (const auto &wheel : model->longitudinal.wheels) {
                        if (!std::all_of(wheel.begin(), wheel.end(), [](float v) { return std::isfinite(v) && v >= 0.f; }))
                            throw std::runtime_error("invalid longitudinal wheel calibration");
                        brakingWheel |= wheel[0] > 0.f && wheel[2] > 0.f && wheel[3] > 0.f && wheel[4] > 0.f && wheel[5] > 0.f;
                    }
                    if (!brakingWheel) throw std::runtime_error("missing longitudinal grip or brake force");
                }
            }
            if (rawControls || bounds.empty() || !model->gearCount || model->gearCount >= model->ratios.size()
                || model->gearUnlockTicks[0] || model->gearUnlockTicks[1])
                throw std::runtime_error("invalid native shift model");
        }
        const size_t audioLane = input.value("audio_lane", 0u);
        if (audioLane >= cars.size() || (!bounds.empty() && (bounds.size() != path.size() || wheels.size() != 4)))
            throw std::runtime_error("invalid audio lane or road edges");
        const auto timing = input.value("race_timing", json::object());
        std::optional<double> targetSeconds;
        if (timing.contains("target_s")) {
            targetSeconds = timing.at("target_s").get<double>();
            if (!std::isfinite(*targetSeconds) || *targetSeconds <= 0.)
                throw std::runtime_error("invalid race HUD target time");
        }
        std::vector<std::array<double, 6>> timingGates;
        for (const auto &gate : timing.value("gates", json::array())) {
            const auto centre = gate.at("centre_xz").get<std::array<double, 2>>();
            const auto forward = gate.at("forward_xz").get<std::array<double, 2>>();
            const auto bounds = gate.at("bounds_m").get<std::array<double, 2>>();
            const std::array row{centre[0], centre[1], forward[0], forward[1], bounds[0], bounds[1]};
            if (!std::all_of(row.begin(), row.end(), [](double value) { return std::isfinite(value); })
                || (forward[0] == 0. && forward[1] == 0.) || bounds[0] > bounds[1])
                throw std::runtime_error("invalid race HUD gate");
            timingGates.push_back(row);
        }
        std::optional<size_t> lapStartGate;
        if (timing.contains("lap_start")) {
            lapStartGate = timing.at("lap_start").get<size_t>();
            if (timingGates.size() < 2 || *lapStartGate >= timingGates.size() - 1)
                throw std::runtime_error("invalid race HUD lap start gate");
        }
        std::vector<Lane> pending(cars.size());
        std::unordered_set<uintptr_t> actors;
        for (size_t i = 0; i < cars.size(); ++i) {
            const auto &data = cars[i];
            const auto actor = data.at("actor").get<uintptr_t>();
            int type = 0;
            if (!actor || !host->mem_read(actor + game::kActorType, &type, sizeof(type)) || type != game::kActorTypeCar)
                throw std::runtime_error("car actor required");
            if (!actors.insert(actor).second) throw std::runtime_error("duplicate car");
            Lane &lane = pending[i];
            if (data.contains("sport_profile")) {
                if (bounds.empty() || pendingPreview || !data.contains("spatial_pedal_edits"))
                    throw std::runtime_error("per-car profiles require spatial Rust sports controls");
                const auto &profile = data.at("sport_profile");
                lane.sportRoad = profile.at("road").get<decltype(lane.sportRoad)>();
                lane.sportEdges = profile.at("edges").get<decltype(lane.sportEdges)>();
                lane.searchTemperature = profile.at("temperature").get<float>();
                const auto finite = [](const auto &table) {
                    return std::all_of(table.begin(), table.end(), [](const auto &row) {
                        return std::all_of(row.begin(), row.end(), [](float x) { return std::isfinite(x); });
                    });
                };
                if (lane.sportRoad.size() != path.size() || lane.sportEdges.size() != bounds.size() ||
                    !finite(lane.sportRoad) || !finite(lane.sportEdges) ||
                    !(*lane.searchTemperature >= 0.f && *lane.searchTemperature <= 1.f))
                    throw std::runtime_error("invalid per-car sports profile");
            }
            lane.offset = data.value("offset", 0.f);
            if (!std::isfinite(lane.offset) || std::abs(lane.offset) > 2) throw std::runtime_error("invalid road offset");
            if (data.contains("draft")) {
                const auto &params = data.at("draft");
                auto &draft = lane.draft;
                draft.speedOffset = params.at("speed_offset");
                draft.shiftOffset = params.at("shift_offset");
                draft.finishAt = params.at("finish_index");
                draft.parkingAt = params.at("handbrake_index");
                draft.parkingHold = params.at("handbrake_ticks");
                if (!std::isfinite(draft.speedOffset) || std::abs(draft.speedOffset) > 3.f ||
                    !std::isfinite(draft.shiftOffset) || std::abs(draft.shiftOffset) > 12.f ||
                    !draft.parkingAt || draft.parkingAt >= draft.finishAt || draft.finishAt >= path.size() ||
                    draft.parkingHold > 10)
                    throw std::runtime_error("invalid long-route controls");
                lane.feedback = {0, draft.finishAt, lane.offset, draft.speedOffset, draft.shiftOffset, 0, 0, 0,
                                 steeringFlags, 0.f};
            }
            if (!bounds.empty() && !lane.feedback.finish) throw std::runtime_error("Rust feedback requires the native route finish");
            lane.vehicle = actor + exe.vehicle;
            const auto table = at<uintptr_t>(lane.vehicle, exe.vehWheels);
            if (at<int>(lane.vehicle, exe.vehWheelCount) != 4 ||
                !host->mem_read(table, lane.wheels.data(), sizeof(lane.wheels)))
                throw std::runtime_error("expected four native wheels");
            for (size_t w = 0; w < lane.wheels.size(); ++w)
                lane.rng[w] = data.at("seed").get<uint32_t>() + 0x9e3779b9u * static_cast<uint32_t>(w);
            lane.commands = data.contains("commands") ? readCommands(data.at("commands")) : common;
            if (data.contains("tick_brake")) {
                const auto &brake = data.at("tick_brake");
                lane.firstBrakeTick = brake.at("first_tick").get<size_t>();
                lane.tickBrake = brake.at("pressures").get<std::vector<float>>();
                if (lane.firstBrakeTick > lane.commands.size() || lane.tickBrake.empty()
                    || lane.tickBrake.size() > lane.commands.size() - lane.firstBrakeTick
                    || !std::all_of(lane.tickBrake.begin(), lane.tickBrake.end(),
                        [](float value) { return value >= 0.f && value <= 1.f; }))
                    throw std::runtime_error("invalid per-tick brake schedule");
            }
            lane.spatialPedals = data.contains("spatial_pedal_edits");
            lane.previewMode = data.value("preview_mode", 0u);
            if (lane.previewMode > 2 || (lane.previewMode && (!pendingPreview || !lane.spatialPedals)))
                throw std::runtime_error("live preview requires a model and spatial controls");
            lane.previewSlot = cadence ? static_cast<unsigned>(i) % cadence : 0;
            if (lane.previewMode) lane.previewLog.reserve((adaptive ? 2 : 1) * (lane.commands.size() / cadence + 1));
            if (lane.spatialPedals && (bounds.empty() || data.contains("pedal_edits")))
                throw std::runtime_error("spatial edits require a single Rust sports road");
            lane.steeringTransition = data.value("steering_transition", 0.f);
            if (!(lane.steeringTransition >= 0.f && lane.steeringTransition <= 1.f)
                || (lane.steeringTransition > 0.f && !lane.spatialPedals))
                throw std::runtime_error("steering transition requires spatial edits and a strength from zero to one");
            if (lane.previewMode) {
                const auto &configuration = input.at("preview_model");
                const auto &policies = configuration.at("plans");
                lane.previewPolicy = data.value("preview_policy", size_t{0});
                if (lane.previewPolicy >= policies.size()
                    || policies.at(lane.previewPolicy) != data.at("spatial_pedal_edits"))
                    throw std::runtime_error("live preview policy differs from the car's controls");
                const float transition = configuration.contains("steering_transitions")
                    ? configuration.at("steering_transitions").at(lane.previewPolicy).get<float>()
                    : configuration.value("steering_transition", 0.f);
                if (transition != lane.steeringTransition)
                    throw std::runtime_error("live preview transition differs from the car's controls");
            }
            if (data.contains("timed_launch")) {
                const auto &launch = data.at("timed_launch");
                lane.launch = {launch.at("hold_ticks"), launch.at("release_ticks"),
                               launch.at("hold_clutch"), launch.at("release_clutch"), launch.at("gas")};
                const auto &timed = lane.launch;
                if (!lane.spatialPedals || timed.holdTicks > lane.commands.size() ||
                    timed.releaseTicks > lane.commands.size() - timed.holdTicks ||
                    !(timed.holdClutch >= 0.f && timed.holdClutch <= 1.f &&
                      timed.releaseClutch >= 0.f && timed.releaseClutch <= 1.f &&
                      timed.gas >= 0.f && timed.gas <= 1.f))
                    throw std::runtime_error("invalid timed launch");
            }
            const auto readEdits = [&](const json &rows, float editEnd) {
                std::vector<PedalEdit> edits;
            for (const auto &row : rows) {
                PedalEdit edit{row.at(0), row.at(1), row.at(2), row.at(3), row.at(4)};
                if (lane.spatialPedals) {
                    edit.steerTrim = row.at(5);
                    edit.clutch = row.at(6);
                    if (row.size() > 7) edit.lineBias = row.at(7);
                    if (row.size() > 8 && !row.at(8).is_null()) {
                        const auto &gear = row.at(8);
                        if (gear.is_object() && gear.contains("clutch_downshift")) {
                            if (!gear.at("clutch_downshift").is_number_integer() || !gear.at("hold_open").is_boolean())
                                throw std::runtime_error("invalid clutch downshift request");
                            edit.targetGear = gear.at("clutch_downshift");
                            if (edit.targetGear <= 0) throw std::runtime_error("clutch downshift requires a forward gear");
                            edit.holdClutchOpen = gear.at("hold_open").get<bool>();
                        } else if (gear.is_object()) {
                            if (!gear.at("gear").is_number_integer() || !gear.at("tick").is_number_integer())
                                throw std::runtime_error("timed gear requires an integer gear and tick");
                            edit.targetGear = gear.at("gear");
                            const auto tick = gear.at("tick").get<int64_t>();
                            if (edit.targetGear <= 0 || tick < 0 || static_cast<uint64_t>(tick) >= lane.commands.size())
                                throw std::runtime_error("invalid timed gear request");
                            edit.gearTick = static_cast<size_t>(tick);
                        } else if (gear.is_number_integer()) {
                            edit.targetGear = gear;
                        } else {
                            throw std::runtime_error("invalid gear request");
                        }
                        if (!model || edit.targetGear < 0 || edit.targetGear > at<int>(lane.vehicle, exe.vehGearMax))
                            throw std::runtime_error("invalid spatial gear target");
                    }
                    if (row.size() > 9 && !row.at(9).is_null()) {
                        const auto &policy = row.at(9);
                        if (policy.contains("onset_deg") || policy.contains("full_deg") ||
                            policy.contains("steering") || policy.contains("throttle_cut")) {
                            FleetStability stability{policy.at("onset_deg"), policy.at("full_deg"),
                                                     policy.at("steering"), policy.at("throttle_cut")};
                            if (!(stability.onsetDeg >= 0.f && stability.fullDeg > stability.onsetDeg && stability.fullDeg <= 90.f &&
                                  stability.steering >= 0.f && stability.steering <= 1.f &&
                                  stability.throttleCut >= 0.f && stability.throttleCut <= 1.f))
                                throw std::runtime_error("invalid stability policy");
                            edit.stability = stability;
                        }
                        if (policy.contains("brake_release") && !policy.at("brake_release").is_null()) {
                            const auto &rule = policy.at("brake_release");
                            FleetBrakeRelease brake{rule.at("release_m_s"), rule.at("full_m_s"), rule.at("pressure"),
                                rule.value("grip_reserve", 0.f)};
                            if (!(brake.releaseSpeed >= 0.f && brake.fullSpeed > brake.releaseSpeed && std::isfinite(brake.fullSpeed)
                                  && brake.pressure >= 0.f && brake.pressure <= 1.f && brake.gripReserve >= 0.f && brake.gripReserve <= 1.f))
                                throw std::runtime_error("invalid speed-based brake release");
                            edit.brakeRelease = brake;
                        }
                        if (policy.contains("drift") && !policy.at("drift").is_null()) {
                            const auto &rule = policy.at("drift");
                            FleetDrift drift{rule.at("start"), rule.at("peak"), rule.at("settle"), rule.at("target_deg"),
                                rule.at("slip_gain"), rule.at("yaw_seconds"), rule.at("wheelbase_m")};
                            if (!(drift.start >= 0.f && drift.start < drift.peak && drift.peak < drift.settle && std::isfinite(drift.settle)
                                  && std::abs(drift.targetDeg) < 90.f && drift.slipGain > 0.f && std::isfinite(drift.slipGain)
                                  && drift.yawSeconds >= 0.f && std::isfinite(drift.yawSeconds)
                                  && drift.wheelbase > 0.f && std::isfinite(drift.wheelbase) && !edit.stability))
                                throw std::runtime_error("invalid drift control policy");
                            edit.drift = drift;
                        }
                        if (!edit.stability && !edit.brakeRelease && !edit.drift) throw std::runtime_error("missing pedal or steering feedback policy");
                    }
                }
                if (!(edit.start >= 0.f && edit.end > edit.start && edit.end <= editEnd) ||
                    (!edits.empty() && edit.start < edits.back().end) ||
                    !((edit.gas >= 0 && edit.gas <= 1 || edit.gas == -1.f && (edit.targetGear >= 0 || edit.stability || edit.brakeRelease || edit.drift)) &&
                      edit.brake >= 0 && edit.brake <= 1 &&
                      edit.steerTrim >= -1 && edit.steerTrim <= 1 && edit.clutch >= -1 && edit.clutch <= 1 &&
                      edit.lineBias >= -1 && edit.lineBias <= 1))
                    throw std::runtime_error("invalid pedal edit");
                edits.push_back(edit);
            }
                return edits;
            };
            const float editEnd = static_cast<float>(lane.spatialPedals ? path.size() - 1 : lane.commands.size());
            lane.pedalEdits = readEdits(data.value(lane.spatialPedals ? "spatial_pedal_edits" : "pedal_edits", json::array()), editEnd);
            if (data.contains("exit_continuations")) {
                if (!rolling || lane.previewMode || !lane.spatialPedals || !lane.tickBrake.empty())
                    throw std::runtime_error("exit selection requires a rolling spatial drive without another override");
                const auto finite = [](const auto &table) {
                    return std::all_of(table.begin(), table.end(), [](const auto &row) {
                        return std::all_of(row.begin(), row.end(), [](float x) { return std::isfinite(x); });
                    });
                };
                for (const auto &option : data.at("exit_continuations")) {
                    ExitContinuation candidate{option.at("road"), option.at("edges"), readEdits(option.at("actions"), editEnd)};
                    if (candidate.road.size() != path.size() || candidate.edges.size() != bounds.size()
                        || !finite(candidate.road) || !finite(candidate.edges))
                        throw std::runtime_error("invalid exit continuation profile");
                    lane.continuations.push_back(std::move(candidate));
                }
            }
            if (rolling) {
                if (!lane.spatialPedals || !model || lane.previewMode || !lane.sportRoad.empty() || !lane.tickBrake.empty())
                    throw std::runtime_error("rolling handoff requires a single spatial policy and no other live override");
                lane.sportRoad = rollingPrefix.at("road").get<decltype(lane.sportRoad)>();
                lane.sportEdges = rollingPrefix.at("edges").get<decltype(lane.sportEdges)>();
                if (lane.sportRoad.size() < 12 || lane.sportRoad.size() != lane.sportEdges.size() || lane.sportRoad.size() > path.size())
                    throw std::runtime_error("invalid rolling prefix profile");
                std::optional<FleetShiftModel> prefixShift;
                if (model->longitudinal.energyPreview) {
                    prefixShift = model;
                    auto &motion = prefixShift->longitudinal;
                    motion.energyPreview = false;
                    motion.serviceRamp = input.at("shift_model").value("prefix_service_ramp", motion.serviceRamp);
                    if (!std::isfinite(motion.serviceRamp) || motion.serviceRamp <= 0.f)
                        throw std::runtime_error("invalid rolling prefix brake ramp");
                }
                lane.handoff = RollingHandoff{rollingPrefix.at("speed_m_s"), std::move(lane.pedalEdits), prefixShift};
                lane.feedback.finish = lane.sportRoad.size() - 1;
                lane.pedalEdits = readEdits(rollingPrefix.at("actions"), static_cast<float>(lane.feedback.finish));
            }
            if (data.contains("second_gear_tick")) {
                const size_t tick = data.at("second_gear_tick");
                if (!tick || tick >= lane.commands.size()) throw std::runtime_error("second gear tick out of range");
                for (auto &c : lane.commands) if (c.gear == 2) c.gear = -2;
                lane.commands[tick].gear = 2;
            }
            for (const auto &edit : data.value("steering_edits", json::array())) {
                const size_t start = edit.at(0), end = edit.at(1);
                const float amount = edit.at(2);
                if (start >= end || end > lane.commands.size()) throw std::runtime_error("steering edit out of range");
                for (size_t tick = start; tick < end; ++tick) lane.commands[tick].steer += amount;
            }
            for (const auto &c : lane.commands) {
                for (float v : {c.gas, c.brake, c.clutch})
                    if (!(v >= 0 && v <= 1)) throw std::runtime_error("invalid pedal");
                if (!(c.steer >= -1 && c.steer <= 1) || c.gear < -2 || c.gear > at<int>(lane.vehicle, exe.vehGearMax))
                    throw std::runtime_error("invalid steer or gear");
            }
            if (lane.commands.empty() || lane.commands.size() > maxTicks) throw std::runtime_error("invalid tick count");
            // The standard car save omits the ray travel and roughness phase.
            // Clone the release wheel state before handing the car to native Tick.
            if (data.contains("wheel_release")) {
                const auto initial = data.at("wheel_release").get<std::array<std::array<uint32_t, 12>, 4>>();
                for (size_t w = 0; w < lane.wheels.size(); ++w) {
                    const auto wheel = lane.wheels[w];
                    std::memcpy(reinterpret_cast<void *>(wheel + 0x70), initial[w].data(), 3 * sizeof(float));
                    std::memcpy(reinterpret_cast<void *>(wheel + 0x1b8), initial[w].data() + 3, 5 * sizeof(float));
                    float rotation[4];
                    std::memcpy(rotation, initial[w].data() + 8, sizeof(rotation));
                    void *frame = at<void *>(wheel, game::kWheelFrame);
                    if (!host->frame_local_write(owner, frame, nullptr, rotation))
                        throw std::runtime_error("could not set the wheel release pose");
                }
            }
            lane.samples.reserve(lane.commands.size() + 1);
            lane.applied.reserve(lane.commands.size());
            auto &flags = at<uint32_t>(lane.vehicle, exe.vehicleFlags);
            flags = (flags | game::kVehAwake) & ~game::kVehCalm;
            at<int>(lane.vehicle, 4) = 0;
            at<int>(lane.vehicle, exe.vehicleFlags + 4) = 0;
            lane.samples.push_back(sample(lane));
            lane.grass.push_back(0);
            lane.wheelMaterials.push_back(0);
        }
        clearLanes();
        if (rolling) {
            rollingPrefix = nullptr;
            rollingEntry = nullptr;
        }
        filterPair = input.value("filter", false) && cars.size() > 1;
        wrongStep = false;
        primaryControls = input.value("primary_controls", false);
        secondaryControls = input.value("secondary_controls", false);
        executing = 0;
        missionTick = 0;
        pairContacts = 0;
        nativeMilliseconds.clear();
        nativeMilliseconds.reserve(maxTicks);
        lanes = std::move(pending);
        previewModel = std::move(pendingPreview);
        previewStart = previewRange[0];
        previewEnd = previewRange[1];
        previewEvery = cadence;
        adaptivePreview = adaptive;
        road = std::move(path);
        edges = std::move(bounds);
        wheelFootprint = std::move(wheels);
        shiftModel = model;
        if (input.value("race_hud", false)) {
            hudLane = audioLane;
            hudGates = std::move(timingGates);
            hudLapStartGate = lapStartGate;
            hudTargetSeconds = targetSeconds;
        }
        for (size_t i = 0; i < lanes.size(); ++i) {
            const auto &lane = lanes[i];
            vehicles.emplace(lane.vehicle, i);
            for (size_t w = 0; w < lane.wheels.size(); ++w) wheelIds.emplace(lane.wheels[w], i * 4 + w);
            auto *proxy = reinterpret_cast<void *>(lane.vehicle + carCollider);
            groupOwners.push_back(proxy);
            groupOwnerSet.insert(proxy);
        }
        if (cars.size() > 1 && input.value("chase", false)) host->camera_override(owner, pairCamera, nullptr);
        if (input.value("main_audio", false)) mainAudioVehicle = lanes[audioLane].vehicle;
        if (mainAudioVehicle && input.value("capture_audio", false)) voiceCapture = mml_fleet_audio_new();
        response(reply, true);
        return 0;
    } catch (const std::exception &e) {
        host->reply_error(reply, e.what());
        return 1;
    }
}

int inspect(const char *args, MmlReply *reply, void *) {
    const auto input = json::parse(args, nullptr, false);
    const size_t index = input.is_object() ? input.value("lane", 0u) : 0u;
    if (index >= lanes.size() || !lanes[index].vehicle) {
        host->reply_error(reply, "lane is not armed");
        return 1;
    }
    const Lane &lane = lanes[index];
    const size_t start = std::min(input.value("start", 0u), static_cast<unsigned>(lane.samples.size()));
    const size_t count = std::min<size_t>(input.value("limit", static_cast<unsigned>(lane.samples.size())), lane.samples.size() - start);
    if (input.value("route", false)) {
        auto rows = json::array();
        const bool wheelMaterials = input.value("wheel_materials", false);
        const bool wheelMaterialMask = input.value("wheel_material_mask", false);
        const float parkingForce = at<float>(lane.vehicle, 0x3b0);
        for (size_t i = start; i < start + count; ++i) {
            const auto &words = lane.samples[i];
            const Controls applied = i ? lane.applied[i - 1] : Controls{};
            rows.push_back({std::bit_cast<float>(words[0]), std::bit_cast<float>(words[1]),
                            std::bit_cast<float>(words[2]), std::bit_cast<float>(words[21]),
                            std::bit_cast<float>(words[23]), static_cast<int32_t>(words[27]), lane.grass[i],
                            applied.steer, applied.gas, applied.brake, applied.clutch, applied.handbrake,
                            parkingForce > 0.f ? std::bit_cast<float>(words[34]) / parkingForce : 0.f,
                            static_cast<int32_t>(words[26]),
                            applied.edgeSteer, applied.edgeSpeed, std::bit_cast<float>(words[28])});
            if (wheelMaterials) {
                auto materials = json::array();
                for (size_t wheel = 0; wheel < lane.wheels.size(); ++wheel) {
                    const size_t base = 35 + 34 * wheel;
                    materials.push_back((words[base + 24] & 8) && std::bit_cast<float>(words[base + 21]) > 0.f
                        ? json(words[base + 23]) : json(nullptr));
                }
                rows.back().push_back(std::move(materials));
            }
            if (wheelMaterialMask) rows.back().push_back(lane.wheelMaterials[i]);
        }
        const size_t tickStart = start ? start - 1 : start;
        const size_t tickEnd = std::min(lane.missionTicks.size(), start + count ? start + count - 1 : size_t{0});
        const auto ticks = lane.missionTicks.begin();
        response(reply, {{"route", std::move(rows)}, {"mission_ticks", std::vector<uint32_t>(ticks + tickStart, ticks + tickEnd)}, {"draws", lane.draws},
                         {"body_exclusions", lane.bodyExclusions}, {"wheel_exclusions", lane.wheelExclusions},
                         {"gear_refused", lane.gearRefused}});
        return 0;
    }
    if (start || count < lane.samples.size()) {
        response(reply, {{"samples", std::vector<Words>(lane.samples.begin() + start, lane.samples.begin() + start + count)}});
        return 0;
    }
    response(reply, {{"samples", lane.samples}, {"mission_ticks", lane.missionTicks}, {"wrong_step", wrongStep}, {"draws", lane.draws},
                     {"body_exclusions", lane.bodyExclusions}, {"wheel_exclusions", lane.wheelExclusions}});
    return 0;
}

int disarm(const char *, MmlReply *reply, void *) {
    host->camera_override(owner, nullptr, nullptr);
    clearLanes();
    response(reply, true);
    return 0;
}

int rolling(const char *args, MmlReply *reply, void *) {
    try {
        const auto data = json::parse(args);
        if (data.value("clear", false)) rollingPrefix = nullptr;
        if (data.contains("prefix")) {
            if (hudLane) throw std::runtime_error("stage the rolling prefix before arming the measured drive");
            const auto &prefix = data.at("prefix");
            const float speed = prefix.at("speed_m_s");
            if (!std::isfinite(speed) || speed <= 0.f) throw std::runtime_error("invalid rolling handoff speed");
            rollingPrefix = prefix;
            rollingEntry = nullptr;
        }
        response(reply, {{"staged", !rollingPrefix.is_null()}, {"entry", rollingEntry}});
        return 0;
    } catch (const std::exception &error) {
        host->reply_error(reply, error.what());
        return 1;
    }
}

int continuation(const char *args, MmlReply *reply, void *) {
    try {
        const auto data = json::parse(args);
        if (!hudLane || *hudLane >= lanes.size()) throw std::runtime_error("no timed driving lane");
        auto &lane = lanes[*hudLane];
        if (lane.continuations.empty() || lane.handoff || lane.samples.size() != lane.tick + 1 || lane.applied.empty())
            throw std::runtime_error("no observed continuation state after the rolling handoff");
        if (data.contains("select")) {
            const auto select = data.at("select").get<size_t>();
            const auto committed = data.at("committed_through").get<size_t>();
            if (lane.chosenContinuation || data.at("tick").get<size_t>() != lane.tick || select > lane.continuations.size()
                || committed < lane.feedback.index || committed >= road.size() - 1)
                throw std::runtime_error("stale continuation selection or invalid committed guide");
            if (select) {
                auto &candidate = lane.continuations[select - 1];
                if (!std::equal(road.begin(), road.begin() + committed + 1, candidate.road.begin())
                    || !std::equal(edges.begin(), edges.begin() + committed + 1, candidate.edges.begin()))
                    throw std::runtime_error("the continuation changes the committed guide");
                lane.sportRoad = std::move(candidate.road);
                lane.sportEdges = std::move(candidate.edges);
                lane.pedalEdits = std::move(candidate.edits);
                lane.nextPedalEdit = 0;
            }
            lane.chosenContinuation = select;
            response(reply, {{"tick", lane.tick}, {"selected", select}});
            return 0;
        }
        std::array<float, 4> spinRamps{};
        for (size_t i = 0; i < spinRamps.size(); ++i) spinRamps[i] = at<float>(lane.wheels[i], 0xc8);
        const auto &words = lane.samples.back();
        response(reply, {{"tick", lane.tick}, {"speed_m_s", std::bit_cast<float>(words[21])}, {"words", words},
            {"rng", lane.rng}, {"wheel_spin_ramps", spinRamps}, {"previous_speed", at<float>(lane.vehicle, previousVehicleSpeed)},
            {"phase", lane.lastRouteIndex}, {"station", lane.feedback.index}, {"pedal", lane.feedback.pedal},
            {"previous_brake", lane.applied.back().brake}});
        return 0;
    } catch (const std::exception &error) {
        host->reply_error(reply, error.what());
        return 1;
    }
}

int audio(const char *args, MmlReply *reply, void *) {
    if (!voiceCapture) {
        host->reply_error(reply, "no Rust voice capture was armed");
        return 1;
    }
    char *result = mml_fleet_audio_read(voiceCapture, args);
    host->reply_append(reply, result, std::strlen(result));
    mml_fleet_audio_free(result);
    return 0;
}

int fleet(const char *, MmlReply *reply, void *) {
    json counts = json::array(), audible = json::array(), shadows = json::array(), feedback = json::array();
    json previews = json::array();
    for (const auto &lane : lanes) {
        counts.push_back(lane.tick);
        feedback.push_back(lane.feedback.ticks);
        audible.push_back(at<uint8_t>(lane.vehicle, vehicleSoundsEnabled) != 0);
        shadows.push_back(at<uint8_t>(lane.vehicle - exe.vehicle, carShadowEnabled) != 0);
        if (previewModel) {
            json observations = json::array();
            size_t snapshots = 0;
            for (const auto &event : lane.previewLog) {
                const auto &m = event.memory;
                const auto &d = event.decision;
                observations.push_back({{"tick", event.tick}, {"rng", event.rng}, {"selected", d.selected},
                    {"previous_speed", event.previousSpeed},
                    {"warning", (d.warning & 1u) != 0}, {"progressive", (d.warning & 2u) != 0},
                    {"clearance", d.clearance}, {"compute_us", d.computeUs}, {"source_tick", d.sourceTick},
                    {"source_age_ms", d.sourceAgeMs}, {"cuda_reply_rejected", (d.warning & 16u) != 0},
                    {"cuda_request_dropped", (d.warning & 32u) != 0}, {"cuda_applied", (d.warning & 64u) != 0},
                    {"cuda_link_failed", (d.warning & 128u) != 0},
                    {"guarded", (d.warning & 4u) != 0}, {"guard_unresolved", (d.warning & 8u) != 0},
                    {"driver", {{"phase", m.phase}, {"brake_ramp", m.brakeRamp}, {"pedal", m.pedal},
                        {"previous_brake", m.previousBrake}, {"station", m.station}, {"cursor", m.cursor},
                        {"command_tick", m.commandTick}}}});
                if ((d.warning & 1u) != 0 && snapshots < 12) {
                    observations.back()["vehicle_words"] = lane.samples[event.tick];
                    observations.back()["wheel_spin_ramps"] = event.spinRamps;
                    ++snapshots;
                }
                if (d.selected > 0) {
                    const auto &a = d.action;
                    observations.back()["action"] = {{"line_bias", a.lineBias}, {"steer", a.steer},
                        {"lift", a.lift}, {"brake", a.brake}, {"clutch", a.clutch},
                        {"handbrake", a.handbrake}, {"hold_ticks", a.holdTicks}, {"gear", a.gear},
                        {"release_handbrake", a.releaseHandbrake}};
                }
            }
            previews.push_back({{"mode", lane.previewMode}, {"policy", lane.previewPolicy},
                {"errors", lane.previewErrors}, {"observations", std::move(observations)}});
        }
    }
    json timing = nullptr;
    if (hudLane) {
        timing = {{"target_s", hudTargetSeconds ? json(*hudTargetSeconds) : json(nullptr)},
                  {"finish_s", hudFinishSeconds ? json(*hudFinishSeconds) : json(nullptr)}};
        if (hudLapStartGate)
            timing["lap_start_s"] = hudLapStartSeconds ? json(*hudLapStartSeconds) : json(nullptr);
    }
    response(reply, {{"ticks", counts}, {"wrong_step", wrongStep}, {"pair_contacts", pairContacts},
                     {"tick_brake_supported", true},
                     {"speed_brake_release_supported", true},
                     {"native_ms", nativeMilliseconds}, {"probe_limit", maxCars},
                     {"audio_enabled", audible}, {"shadows_enabled", shadows},
                     {"feedback_backend", edges.empty() ? "legacy" : "rust"}, {"feedback_ticks", feedback},
                     {"adaptive_steering", !lanes.empty() && (lanes.front().feedback.rawControls & adaptiveSteeringFlag) != 0},
                     {"adaptive_steering_from", lanes.empty() ? 0u : mml_fleet_adaptive_steering_start(lanes.front().feedback.rawControls)},
                     {"preview_tracking", !lanes.empty() && (lanes.front().feedback.rawControls & previewTrackingFlag) != 0},
                     {"physical_pedals", shiftModel && shiftModel->longitudinal.serviceRamp > 0.f},
                     {"hud_frames", hudFrames}, {"race_timing", std::move(timing)},
                     {"previews", std::move(previews)}});
    return 0;
}

int graphics(const char *args, MmlReply *reply, void *) {
    const auto input = json::parse(args, nullptr, false);
    const auto mission = at<uintptr_t>(exe.missionPtr, 0);
    if (!input.is_object() || !mission) {
        host->reply_error(reply, "no graphics settings in the active mission");
        return 1;
    }
    if (input.value("lite", false)) {
        if (graphicsMission != mission) {
            graphicsMission = mission;
            savedQuality = {at<uint32_t>(mission, missionShadows), at<uint32_t>(mission, missionParticles)};
        }
        at<uint32_t>(mission, missionShadows) = 0;
        at<uint32_t>(mission, missionParticles) = 0;
    } else {
        restoreGraphics();
    }
    response(reply, {{"shadows", at<uint32_t>(mission, missionShadows)},
                     {"particles", at<uint32_t>(mission, missionParticles)}});
    return 0;
}

int saveRelease(const char *args, MmlReply *reply, void *) {
    const auto input = json::parse(args, nullptr, false);
    const auto actor = input.is_object() ? input.value("actor", uintptr_t{0}) : 0;
    int type = 0;
    if (!actor || !host->mem_read(actor + game::kActorType, &type, sizeof(type)) || type != game::kActorTypeCar ||
        !game::CarStateSave(reinterpret_cast<void *>(actor), &releaseState)) {
        releaseState.clear();
        host->reply_error(reply, "could not save the release state");
        return 1;
    }
    response(reply, true);
    return 0;
}

int spawnGroup(const char *args, MmlReply *reply, void *) {
    try {
        const auto input = json::parse(args);
        const auto count = input.at("count").get<unsigned>();
        const auto model = input.value("model", std::string("thunderbird00.i3d"));
        const auto p = input.at("staging").get<std::array<float, 3>>();
        const auto d = input.at("direction").get<std::array<float, 3>>();
        if (releaseState.empty() || !count || count > 32 || spawned.size() + count > maxCars)
            throw std::runtime_error("invalid spawn group or missing release snapshot");
        const MmlVec3 pos{p[0], p[1], p[2]}, dir{d[0], d[1], d[2]};
        auto result = json::array();
        for (unsigned i = 0; i < count; ++i) {
            // world.spawn is a host command. Its native construction and settle run at game precision.
            const unsigned fpu = _control87(0, 0);
            _control87(_PC_24, _MCW_PC);
            void *actor = host->actor_spawn(owner, MML_ACTOR_CAR, model.c_str(), &pos, &dir);
            _control87(fpu, _MCW_PC);
            if (!actor) throw std::runtime_error("native actor creation failed");
            const auto address = reinterpret_cast<uintptr_t>(actor);
            spawned.insert(address);
            if (!game::CarStateLoad(actor, releaseState)) throw std::runtime_error("native release restore failed");
            if (graphicsMission) {
                using Shadows = void(__thiscall *)(void *, bool);
                reinterpret_cast<Shadows>(enableCarShadow)(actor, false);
                at<uint8_t>(address, exe.carParticles) = 0;
            }
            result.push_back(address);
        }
        response(reply, result);
        return 0;
    } catch (const std::exception &error) {
        host->reply_error(reply, error.what());
        return 1;
    }
}

int removeGroup(const char *, MmlReply *reply, void *) {
    if (!lanes.empty()) {
        host->reply_error(reply, "disarm the fleet before removing it");
        return 1;
    }
    for (const auto address : spawned) host->actor_remove(owner, reinterpret_cast<void *>(address));
    spawned.clear();
    response(reply, true);
    return 0;
}

bool calls(uintptr_t site, uintptr_t destination) {
    return at<uint8_t>(site, 0) == 0xe8 && site + 5 + at<int32_t>(site, 1) == destination;
}
}

MML_EXPORT int mml_mod_load(const MmlHost *api, MmlMod *mod) {
    if (std::strcmp(api->game_build(), "1.2") || !calls(beforeTick, exe.vehicleTick)) return 1;
    host = api;
    owner = mod;
    game::g_exe = &exe;
    if (at<uint16_t>(gameTick, 0) != 0xa164 || !api->hook_mid(mod, gameTick, wakeActors, nullptr)) return 1;
    if (!api->hook_mid(mod, beforeTick, before, nullptr) || !api->hook_mid(mod, afterTick, after, nullptr)) return 1;
    if (!calls(carAudioCall, enableVehicleSounds) || !api->hook_mid(mod, carAudioCall, fleetAudio, nullptr)) return 1;
    if (!calls(carShadowCall, enableCarShadow) || !api->hook_mid(mod, carShadowCall, fleetShadow, nullptr)) return 1;
    for (uintptr_t site : bodySites)
        if (!calls(site - 5, 0x5C3D10) || !api->hook_mid(mod, site, body, nullptr)) return 1;
    if (!calls(0x4E7109, 0x5D5910) ||
        !api->hook(mod, lineQuery, reinterpret_cast<void *>(wheelLine), reinterpret_cast<void **>(&originalLine))) return 1;
    if (!calls(0x4E65D0, exe.vehicleWheelsColl) ||
        !api->hook(mod, exe.vehicleWheelsColl, reinterpret_cast<void *>(wheelSolve),
                   reinterpret_cast<void **>(&originalWheelSolve))) return 1;
    for (uintptr_t site : randomSites)
        if (at<uint8_t>(site, 0) != 0x99 || !api->hook_mid(mod, site, roughness, nullptr)) return 1;
    api->command(mod, "arm", "Arm the lab car schedules at the native Tick call", arm, nullptr);
    api->command(mod, "rolling", "Stage a drive-policy handoff at an upward crossing and read its native sample", rolling, nullptr);
    api->command(mod, "continuation", "Read a native continuation state or apply a prepared option at that tick", continuation, nullptr);
    api->command(mod, "trace", "Read the native words and collision exclusion counts for a car", inspect, nullptr);
    api->command(mod, "audio", "Read the selected car's captured native sound buffers", audio, nullptr);
    api->command(mod, "fleet", "Read fleet step counts, collision events and native time", fleet, nullptr);
    api->command(mod, "graphics", "Temporarily simplify the lab mission's graphics", graphics, nullptr);
    api->command(mod, "save_release", "Save the native Bolt start for batch creation", saveRelease, nullptr);
    api->command(mod, "spawn_group", "Create and restore a batch of one native car model", spawnGroup, nullptr);
    api->command(mod, "remove_group", "Remove only the cars made by spawn_group", removeGroup, nullptr);
    api->command(mod, "disarm", "Give the selected actors back to the game scheduler", disarm, nullptr);
    api->subscribe(mod, MML_EVENT_MISSION_TICK, endTick, nullptr);
    api->subscribe(mod, MML_EVENT_RENDER_WORLD, drawRaceHud, nullptr);
    api->subscribe(mod, MML_EVENT_MISSION_CLOSE, missionClose, nullptr);
    api->subscribe(mod, MML_EVENT_CAR_CRASH, crashEvent, nullptr);
    return 0;
}

MML_EXPORT void mml_mod_unload(MmlMod *) {
    restoreGraphics();
}
