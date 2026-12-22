// The retail ExeBuild and the native MmlEngineCars both describe C_Vehicle.
// These two fields have independent offsets on a source port.
template<class Layout>
MmlCarDriveState ReadDriveState(void *actor, const Layout &l, int effective, int clutch) {
    const auto *v = static_cast<const unsigned char *>(actor) + l.vehicle;
    auto scalar = [&](int off) { float x; std::memcpy(&x, v + off, sizeof x); return x; };
    auto gear = [&](int off) { int x; std::memcpy(&x, v + off, sizeof x); return x; };
    MmlCarDriveState state{};
    state.size = sizeof state;
    state.engine_on = v[l.vehEngineOn] != 0;
    state.gear = gear(l.vehGear);
    state.gear_effective = gear(effective);
    state.gear_max = gear(l.vehGearMax);
    state.rpm = state.engine_on ? scalar(l.vehRps) * 60.0f : 0.0f;
    state.rpm_max = scalar(l.vehRpsMax) * 60.0f;
    state.speed = scalar(l.vehSpeed);
    state.fuel = scalar(l.vehFuel);
    state.fuel_tank = scalar(l.vehFuelTank);
    const float maxEnergy = scalar(l.vehEngineHealthMax);
    state.engine_health = maxEnergy > 1e-4f ? scalar(l.vehEngineHealth) / maxEnergy : 0.0f;
    state.steer_angle = scalar(l.vehSteer);
    state.steer_wanted = scalar(l.vehSteerWanted);
    state.steer_max = scalar(l.vehSteerMax);
    state.clutch = scalar(clutch);
    return state;
}
