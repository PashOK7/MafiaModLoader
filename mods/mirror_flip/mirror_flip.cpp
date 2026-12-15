// mirror_flip: the world drawn mirrored left to right, one second normal, one second mirrored.
//
// A graphics-bridge pass (docs/MODDING.md "Effects over the frame"): a pixel shader (mirror_flip.hlsl) samples the
// frame's colour at the mirrored x and lays it over the frame with alpha 1. The HUD and the menus are drawn after
// the passes, so they stay normal; only the 3D world flips.
//
// The phase follows the wall clock: `period` seconds normal, then `period` seconds mirrored, and so on.
// Commands: mirror_flip.status. Settings (config.json): period (seconds per phase), hotkey (F10 on/off).
#include <windows.h>
#include <d3d11.h>
#include <cstdio>
#include "mml/mml.h"
#include "shaders/PsMirror.h"

namespace {
const MmlHost *H;
MmlMod *M;
int g_pass;
float g_period = 1.0f;   // seconds of each phase
bool g_on = true;
unsigned g_frames;
unsigned g_mirrored;

ID3D11PixelShader *g_ps;
ID3D11Buffer *g_cb;
unsigned g_madeFor;   // the device generation they were made on

template <class T> void SafeRelease(T *&p) { if (p) { p->Release(); p = nullptr; } }

void ReadSettings() {
    g_period = static_cast<float>(H->config_number(M, "period", 1.0));
    if (g_period < 0.05f) g_period = 0.05f;
}

bool Make(ID3D11Device *d) {
    SafeRelease(g_ps);
    SafeRelease(g_cb);
    if (FAILED(d->CreatePixelShader(kPsMirror, sizeof kPsMirror, nullptr, &g_ps))) return false;
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = 16;
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    return SUCCEEDED(d->CreateBuffer(&bd, nullptr, &g_cb));
}

void Pass(const MmlGfxFrame *f, void *) {
    if (!g_on) return;   // switched off with the hotkey
    auto *d = static_cast<ID3D11Device *>(f->device);
    auto *ctx = static_cast<ID3D11DeviceContext *>(f->context);
    if (g_madeFor != f->generation || !g_ps) {
        if (!Make(d)) return;
        g_madeFor = f->generation;
    }
    // the phase of the cycle from the wall clock: period normal, period mirrored
    double t = GetTickCount64() / 1000.0;
    bool mirror = static_cast<int>(t / g_period) % 2 == 1;
    const float cb[4] = {mirror ? 1.0f : 0.0f, 0, 0, 0};
    ctx->UpdateSubresource(g_cb, 0, nullptr, cb, 0, 0);
    ctx->PSSetConstantBuffers(1, 1, &g_cb);
    ctx->PSSetShader(g_ps, nullptr, 0);
    ctx->Draw(3, 0);   // the bridge's full-screen triangle (its vertex shader is bound)
    g_frames++;
    if (mirror) g_mirrored++;
}

void OnEvent(const MmlEvent *ev, void *) {
    if (ev->type == MML_EVENT_CONFIG_CHANGED) ReadSettings();
}

void OnHotkey(void *) {
    g_on = !g_on;
    H->log(M, MML_LOG_INFO, "mirror_flip %s", g_on ? "on" : "off");
}

int Status(const char *, MmlReply *r, void *) {
    char out[192];
    snprintf(out, sizeof out,
             "{\"pass\":%d,\"on\":%s,\"period\":%.2f,\"frames\":%u,\"mirrored\":%u,\"generation\":%u}",
             g_pass, g_on ? "true" : "false", g_period, g_frames, g_mirrored, g_madeFor);
    // (g_mirrored is unsigned: %u)
    H->reply_append(r, out, static_cast<size_t>(-1));
    return 0;
}
} // namespace

MML_EXPORT int mml_mod_load(const MmlHost *host, MmlMod *mod) {
    H = host;
    M = mod;
    if (!MML_HAS(H, gfx_pass)) return 1;   // a loader without the graphics bridge
    ReadSettings();
    g_pass = H->gfx_pass(M, 100, Pass, nullptr);
    H->subscribe(M, MML_EVENT_CONFIG_CHANGED, OnEvent, nullptr);
    H->hotkey(M, H->config_string(M, "hotkey", "F10"), OnHotkey, nullptr);
    H->command(M, "status", "the pass, the phase period, frames drawn", Status, nullptr);
    H->log(M, MML_LOG_INFO, "mirror_flip loaded (period %.2f s per phase)", g_period);
    return g_pass ? 0 : 3;
}

MML_EXPORT void mml_mod_unload(MmlMod *) {
    SafeRelease(g_ps);   // (the pass is taken back by the loader)
    SafeRelease(g_cb);
}
