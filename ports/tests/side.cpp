// Native half of the two-process channel fixture. Never packaged.
#include "mml/side.h"

static const MmlSideHost *H;
static MmlSideChannel *rx, *tx;
static int exchange(MmlSideMod *, const char *, MmlSideReply *reply, void *) {
    uint64_t value = 0, version = 0;
    if (!H->channel_wait(rx, 0, 1000) || H->channel_read(rx, &value, sizeof value, &version) != sizeof value ||
        !version || value != 0x1234567887654321ull) return 1;
    value ^= 0xffffffffffffffffull;
    if (!H->channel_write(tx, &value, sizeof value)) return 1;
    H->reply_append(reply, "true", 4);
    return 0;
}
MML_EXPORT uint32_t mml_side_api(void) { return MML_SIDE_API_VERSION; }
MML_EXPORT int mml_side_load(const MmlSideHost *api, MmlSideMod *mod) {
    H = api;
    rx = H->channel_open(mod, "request", 8);
    tx = H->channel_open(mod, "reply", 8);
    return rx && tx && H->command(mod, "exchange", "channel reply", exchange, nullptr) ? 0 : 1;
}
MML_EXPORT void mml_side_unload(MmlSideMod *) {}
