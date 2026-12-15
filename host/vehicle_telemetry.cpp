// C_Vehicle::Move consumes the prepared wheel geometry and writes tyre forces before
// DoWheelsCollision prepares the next contact. Keep the two generations separate.
#include "host.h"
#include "mml/game/game_build.h"
#include "mml/game/game.h"

namespace host {
namespace {
using MoveFn = char(__fastcall *)(void *, void *, float, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
MoveFn originalMove;
uint64_t sequence;

struct NativeStep {
    MmlVehicleTelemetry sample;
    void *wheels[MML_TELEMETRY_WHEELS];
};

bool CaptureInputs(game::Car car, float dt, NativeStep &step) {
    const auto &e = game::Exe();
    auto &s = step.sample;
    __try {
        const int count = car.WheelCount();
        if (count <= 0 || count > MML_TELEMETRY_WHEELS) return false;
        s.size = sizeof s;
        s.dt = dt;
        s.wheel_count = count;
        s.centre = car.v<MmlVec3>(e.vehCentre);
        s.velocity = car.v<MmlVec3>(e.vehVelocity);
        const auto turn = car.AngularVelocity();
        s.angular_velocity = {-turn.x, -turn.y, -turn.z};
        s.forward = car.v<MmlVec3>(e.vehAxes);
        s.right = car.v<MmlVec3>(e.vehAxes + 12);
        s.up = car.v<MmlVec3>(e.vehAxes + 24);
        s.mass = car.v<float>(e.vehMass);
        s.speed = car.Speed();
        s.steer = car.SteerAngle();
        s.steer_wanted = car.SteerWanted();
        s.brake = car.v<float>(e.vehBrake);
        s.handbrake_force = car.v<float>(e.vehHandbrake);
        s.engine_on = car.EngineOn();
        s.steer_limit = car.SteerMax();
        s.rps = car.v<float>(e.vehRps);
        s.gear = car.Gear();
        s.effective_gear = car.EffectiveGear();
        s.clutch = car.v<float>(e.vehGear + 0x7C);
        if (s.effective_gear && s.effective_gear >= -1 && s.effective_gear <= car.GearMax())
            s.ratio = car.v<float>(e.vehGear + 0x10 + 4 * s.effective_gear);
        for (int i = 0; i < count; ++i) {
            void *w = car.Wheel(i);
            if (!w) return false;
            step.wheels[i] = w;
            auto &t = s.wheels[i];
            t.input_flags = game::at<uint32_t>(w, game::kWheelFlags);
            t.mount = game::at<MmlVec3>(w, 0x10);
            t.hub = game::at<MmlVec3>(w, 0x1C);
            t.radius = game::at<float>(w, t.input_flags & MML_TIRE_PUNCTURED ? 0x110 : 0x10C);
            t.length = game::at<float>(w, game::kWheelCompression);
            t.rest_length = game::at<float>(w, game::kWheelFreeLength);
            t.stiffness = game::at<float>(w, game::kWheelStiffness);
            t.damping[0] = game::at<float>(w, game::kWheelDamper);
            t.damping[1] = game::at<float>(w, game::kWheelDamper + 4);
            t.contact.size = sizeof t.contact;
            if (!CarWheelContact(car.car, i, &t.contact)) return false;
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool CaptureOutputs(game::Car car, NativeStep &step) {
    auto &s = step.sample;
    constexpr unsigned results = MML_TIRE_SQUEAL | MML_TIRE_LOCKED | MML_TIRE_SPIN | MML_TIRE_SLIDE;
    __try {
        if (game::PlayerCar() != car.car || car.WheelCount() != static_cast<int>(s.wheel_count)) return false;
        s.velocity_after = car.v<MmlVec3>(game::Exe().vehVelocity);
        for (uint32_t i = 0; i < s.wheel_count; ++i) {
            void *w = step.wheels[i];
            if (car.Wheel(i) != w) return false;
            auto &t = s.wheels[i];
            t.flags = t.input_flags & ~results;
            if (!(t.contact.flags & MML_WHEEL_GROUNDED)) continue;
            t.flags |= game::at<uint32_t>(w, game::kWheelFlags) & results;
            t.contact.tire_force = game::at<MmlVec3>(w, 0x7C);
            // Both Move versions bypass the FSIN store on handbraked wheels.
            t.slip_valid = !(t.input_flags & MML_TIRE_HANDBRAKE) || s.handbrake_force < 0.001f;
            t.contact.slip_sine = t.slip_valid ? game::at<float>(w, 0x108) : 0.0f;
            t.longitudinal_limit = game::at<float>(w, 0xA0);
            t.lateral_limit = game::at<float>(w, 0xA4);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// Keep the large snapshot off the stack of traffic cars.
__declspec(noinline) char ObserveMove(game::Car car, void *vehicle, void *edx, float dt,
                                     uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t f) {
    NativeStep step{};
    const bool captured = CaptureInputs(car, dt, step);
    const char result = originalMove(vehicle, edx, dt, a, b, c, d, f);
    if (captured && result && CaptureOutputs(car, step)) {
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        step.sample.timestamp_qpc = now.QuadPart;
        step.sample.sequence = ++sequence;
        MmlEvent event{};
        event.size = sizeof event;
        event.type = MML_EVENT_VEHICLE_PHYSICS_STEP;
        event.actor = car.car;
        event.dt = dt;
        event.telemetry = &step.sample;
        DispatchVehicleSample(event);
    }
    return result;
}

char __fastcall VehicleMove(void *vehicle, void *edx, float dt,
                            uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t f) {
    if (GetCurrentThreadId() == MainThread() && VehicleSubscribers(MML_EVENT_VEHICLE_PHYSICS_STEP)) {
        void *car = static_cast<uint8_t *>(vehicle) - game::Exe().vehicle;
        if (game::PlayerCar() == car) return ObserveMove(game::Car(car), vehicle, edx, dt, a, b, c, d, f);
    }
    return originalMove(vehicle, edx, dt, a, b, c, d, f);
}
} // namespace

bool EnsureVehicleTelemetry(std::string *error) {
    if (originalMove) return true;
    if (!game::g_exe || !game::Exe().vehicleMove) {
        *error = "native vehicle substeps unavailable";
        return false;
    }
    return HookAdd(nullptr, game::Exe().vehicleMove, reinterpret_cast<void *>(&VehicleMove),
                   reinterpret_cast<void **>(&originalMove), error);
}
} // namespace host
