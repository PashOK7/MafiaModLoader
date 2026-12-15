#pragma once

struct FleetVehicle {
    std::array<float, 2> pos, forward, velocity;
    float speed, yawRate, steerAngle, lock, rps, clutch;
    int gear, effectiveGear;
};

struct FleetLongitudinalModel {
    std::array<std::array<float, 6>, 4> wheels;
    float serviceRamp;
    bool energyPreview;
};

struct FleetShiftModel {
    std::array<float, 14> power;
    std::array<std::array<float, 2>, 5> curve;
    std::array<std::array<float, 2>, 8> ratios;
    float massRadius, rolling, aero;
    size_t gearCount;
    std::array<uint32_t, 8> gearUnlockTicks;
    FleetLongitudinalModel longitudinal;
};

struct FleetState {
    size_t index, finish;
    float offset, speedOffset, shiftOffset;
    int shiftTicks, targetGear;
    size_t ticks;
    int rawControls;
    float pedal;
    float lineBias;
};

struct FleetCommand {
    float steer, gas, brake, clutch;
    int gear;
    float edgeSteer, edgeSpeed, routeIndex;
    float edgeGasLimit, edgeBrakeFloor;
};

struct FleetStability {
    float onsetDeg, fullDeg, steering, throttleCut;
};

struct FleetDrift {
    float start, peak, settle, targetDeg, slipGain, yawSeconds, wheelbase;
    bool operator==(const FleetDrift &) const = default;
};
static_assert(sizeof(FleetDrift) == 28);

struct FleetBrakeRelease {
    float releaseSpeed, fullSpeed, pressure, gripReserve;
};

struct FleetBrakeContact {
    std::array<float, 3> velocity, rolling;
    float longitudinalLimit, serviceForce, fullGripSine;
};
static_assert(sizeof(FleetBrakeContact) == 36);

struct FleetPreviewAction {
    float lineBias, steer, lift, brake, clutch;
    bool handbrake;
    uint8_t holdTicks, gear;
    bool releaseHandbrake;
};
static_assert(sizeof(FleetPreviewAction) == 24);

struct FleetPreviewMemory {
    float phase, brakeRamp, pedal, previousBrake;
    uint32_t station, cursor, commandTick;
};
static_assert(sizeof(FleetPreviewMemory) == 28);

struct FleetPreviewDecision {
    FleetPreviewAction action;
    int32_t selected;
    uint32_t warning; // Contact risk, progressive recovery, guarded mode, no verified recovery.
    float clearance, computeUs;
    uint32_t sourceTick;
    float sourceAgeMs;
};

extern "C" {
void *mml_fleet_preview_new(const uint8_t *, size_t);
void mml_fleet_preview_drop(void *);
uint8_t mml_fleet_preview_step(const void *, size_t, size_t, const uint32_t *, const uint32_t *,
                                const float *, float previous_speed, const FleetPreviewMemory *,
                                FleetPreviewDecision *, uint8_t submit, uint32_t tick);
float mml_fleet_analog_steer(float, float);
float mml_fleet_steering_transition(float, float, float, float, float, float, float);
void mml_fleet_stability(const FleetStability *, float, float, float, float, float, float *, float *);
float mml_fleet_drift_steering(const FleetDrift *, const std::array<float, 5> *, size_t,
                              float, float, float, float, float, float, float, float);
float mml_fleet_brake_release(FleetBrakeRelease, float);
float mml_fleet_contact_brake(float, float, const std::array<FleetBrakeContact, 4> *);
int mml_fleet_scheduled_gear(const FleetShiftModel *, uint32_t, int, int, float, float);
int mml_fleet_clutch_downshift(const FleetShiftModel *, uint32_t, bool, const FleetVehicle *, size_t,
                               float *, float *, float *);
int mml_fleet_physical_gear(const FleetShiftModel *, float, float, float, int, int, size_t, float, float, bool);
double mml_fleet_gate_crossing(const std::array<double, 6> *, float, float, float, float);
int mml_fleet_adaptive_steering_flags(uint32_t from);
uint32_t mml_fleet_adaptive_steering_start(int flags);
void mml_fleet_feedback(const std::array<float, 5> *, const std::array<float, 2> *, size_t, const std::array<float, 2> *,
                        const FleetVehicle *, FleetState *, FleetCommand *, const FleetShiftModel *, bool directBrake);
void *mml_fleet_audio_new();
void mml_fleet_audio_drop(void *);
void mml_fleet_audio_tick(void *, uintptr_t);
char *mml_fleet_audio_read(void *, const char *);
void mml_fleet_audio_free(char *);
}
