#include "mml/mml.h"

/* Deliberately compiled as C. Also verify the host rejects a short record
 * without overwriting the caller or another client's claim. */
int SamplePacingC(const MmlHost *h, MmlMod *m, MmlPacingState *out) {
    if (!MML_HAS(h, pacing_state) || !MML_HAS(h, pacing_policy)) return 0;
    out->size = sizeof(*out) - 1;
    out->frames = UINT64_MAX;
    if (h->pacing_state(m, out) || out->frames != UINT64_MAX) return 0;
    out->size = sizeof *out;
    return h->pacing_state(m, out);
}
