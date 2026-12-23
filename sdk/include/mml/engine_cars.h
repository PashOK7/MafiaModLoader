#ifndef MML_ENGINE_CARS_H
#define MML_ENGINE_CARS_H

/* Optional, borrowed for the lifetime of the engine binding. The first
 * offset is relative to C_car. veh* offsets start at its C_Vehicle base,
 * wheel* offsets at an individual S_wheel. Axes are forward, right, up.
 * The wheel table contains native pointers, not packed game-file indices.
 * material_for_row resolves the native tyre/surface pair, or returns -1. */
typedef struct MmlEngineCars {
    unsigned size;
    unsigned vehicle;
    unsigned vehPos, vehCentre, vehTurn, vehMass, vehVelocity;
    unsigned vehSpeed, vehRps, vehRpsMax, vehEngineOn, vehFuel;
    unsigned vehFuelTank, vehEngineHealth, vehEngineHealthMax, vehSteerMax, vehSteerWanted;
    unsigned vehSteer, vehSteerLinearity, vehDirect, vehGear, vehEffective;
    unsigned vehGearMax, vehClutch, vehAxes, vehFlags, vehStep;
    unsigned vehStepMax, vehWheels, vehWheelCount;
    unsigned wheelFrame, wheelPoint, wheelLoad, wheelNormal, wheelVelocity;
    unsigned wheelRolling, wheelForce, wheelSpring, wheelStiffness, wheelLength;
    unsigned wheelCompression, wheelType, wheelRow, wheelMaterial, wheelSlip;
    unsigned wheelFlags;
    int (__cdecl *material_for_row)(int tyre, int surface);
    /* Optional solver hooks. Index ratios by signed gear, -1 for reverse. */
    unsigned vehBrake, vehHandbrake, vehRatios;
    unsigned wheelMount, wheelHub, wheelRadius, wheelFlat;
    unsigned wheelExtend, wheelCompress, wheelLong, wheelLateral;
    int samples, contacts;
    /* Optional driver input (thiscall on i386, Windows x64 on AMD64).
     * Setters take the vehicle subobject. Return nonzero on acceptance. */
    void *player_drive;
    unsigned vehAutomatic, vehClutchValue;
    int (__cdecl *set_gear)(void *vehicle, int gear);
    int (__cdecl *set_clutch)(void *vehicle, float coupling);
} MmlEngineCars;

#endif
