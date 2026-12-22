// Shared between retail Move and native engine callbacks. Vehicle samples
// stay off the event history because they are borrowed at solver frequency.
uint64_t sequence;

struct NativeStep {
    MmlVehicleTelemetry sample;
    void *wheels[MML_TELEMETRY_WHEELS];
};

void PublishMove(void *actor, NativeStep &step) {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    step.sample.timestamp_qpc = now.QuadPart;
    step.sample.sequence = ++sequence;
    MmlEvent event{};
    event.size = sizeof event;
    event.type = MML_EVENT_VEHICLE_PHYSICS_STEP;
    event.actor = actor;
    event.dt = step.sample.dt;
    event.telemetry = &step.sample;
    DispatchVehicleSample(event);
}
