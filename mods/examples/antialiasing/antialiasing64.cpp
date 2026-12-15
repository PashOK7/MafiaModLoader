#include <mml/side.h>

#include "backends.h"

namespace {
bool fsrLoaded, dlssLoaded;
}

MML_EXPORT uint32_t mml_side_api(void) { return MML_SIDE_API_VERSION; }

MML_EXPORT int mml_side_load(const MmlSideHost *host, MmlSideMod *mod) {
#ifdef MML_ANTIALIASING_FSR
    fsrLoaded = antialiasing::LoadFsrSide(host, mod) == 0;
#endif
#ifdef MML_ANTIALIASING_DLSS
    dlssLoaded = antialiasing::LoadDlssSide(host, mod) == 0;
#endif
    return fsrLoaded || dlssLoaded ? 0 : 1;
}

MML_EXPORT void mml_side_unload(MmlSideMod *) {
#ifdef MML_ANTIALIASING_DLSS
    if (dlssLoaded) antialiasing::UnloadDlssSide();
#endif
#ifdef MML_ANTIALIASING_FSR
    if (fsrLoaded) antialiasing::UnloadFsrSide();
#endif
}
