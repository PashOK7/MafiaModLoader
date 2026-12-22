#pragma once
// Both IJoy builds expose DirectInput 7 ANSI devices. Query the open
// device without acquiring it, sending feedback, or changing ownership.
#include "host.h"
#define DIRECTINPUT_VERSION 0x0700
#include <dinput.h>
#include <cstdio>

namespace host::joy {
inline std::string GuidText(const GUID &g) {
    char s[40];
    snprintf(s, sizeof s, "%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X", g.Data1, g.Data2, g.Data3, g.Data4[0],
             g.Data4[1], g.Data4[2], g.Data4[3], g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7]);
    return s;
}

inline BOOL CALLBACK CollectEffect(const DIEFFECTINFOA *info, void *context) {
    const GUID *const types[] = {&GUID_ConstantForce, &GUID_RampForce, &GUID_Square, &GUID_Sine, &GUID_Triangle,
                                 &GUID_SawtoothUp, &GUID_SawtoothDown, &GUID_Spring, &GUID_Damper,
                                 &GUID_Inertia, &GUID_Friction};
    for (unsigned i = 0; i < ARRAYSIZE(types); ++i)
        if (IsEqualGUID(info->guid, *types[i])) *static_cast<uint32_t *>(context) |= 1u << i;
    return DIENUM_CONTINUE;
}

inline bool DeviceCaps(IDirectInputDevice7A *device, MmlFfbDevice *out) {
    if (!device) return false;
    __try {
        DIDEVCAPS caps{};
        caps.dwSize = sizeof caps;
        out->capabilities_result = device->GetCapabilities(&caps);
        out->capable = SUCCEEDED(out->capabilities_result) && (caps.dwFlags & DIDC_FORCEFEEDBACK);
        out->enumeration_result = out->capable ? device->EnumEffects(CollectEffect, &out->effects, DIEFT_ALL) : S_FALSE;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
} // namespace host::joy
