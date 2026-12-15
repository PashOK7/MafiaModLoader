// The graphics bridge on DXVK (gfx_vk.cpp): the game's Direct3D 9 may be DXVK's (its d3d9.dll beside the game, which
// dxwrapper loads before the system's), whose shared handles are Vulkan's own and cannot be opened by Direct3D 11.
// There each shared texture is two: the Direct3D 9 one (DXVK's image) and a Direct3D 11 one made shared by Direct3D
// 11 and imported into DXVK's Vulkan device, copied on DXVK's queue at each hand-over between the two devices.
#pragma once
#include <d3d9.h>
#include <d3d11.h>
#include <string>

namespace host {
namespace gfxvk {

struct Link;   // one texture's two halves and their copies

// The game's device is DXVK's: Vulkan made ready for the copies (true). False with why empty: not DXVK (Direct3D 9Ex
// shares by handle); false with why: DXVK, but its device cannot take the copies (why says what is missing).
bool Start(IDirect3DDevice9 *dev9, std::string *why);
bool On();
void Stop();                                   // every link freed first
bool IsDxvk(IDirect3DDevice9 *dev9);           // DXVK's device (its interop interface answers)
uintptr_t TextureIdentity(IDirect3DBaseTexture9 *texture); // DXVK trace handle, or the native interface value
bool Luid(LUID *out);                          // the adapter of DXVK's Vulkan device (Start first)

// The hand-overs ordered on the GPU: two fences of Direct3D 11 (11.4) shared with DXVK's device as timeline
// semaphores (DXVK enables VK_KHR_external_semaphore_win32 where the driver has it). True: To11 and To9 wait for
// nothing on the CPU (Gpu()); false and why: they wait for their copies as before. Made once a device (Stop frees).
bool Fences(ID3D11Device *dev11, ID3D11DeviceContext *ctx, std::string *why);
bool Gpu();

// The Direct3D 11 half of a Direct3D 9 texture (made by the caller, D3DPOOL_DEFAULT, no shared handle): a shared
// texture of the same size and format (render target and shader resource), imported into DXVK's device. Null and why
// when it cannot be.
Link *Make(IDirect3DTexture9 *t9, ID3D11Device *dev11, ID3D11Texture2D **t11, std::string *why);
// A single R32F allocation written by DXVK and read by Direct3D 11. Only available with GPU fences.
Link *MakeShadowAlias(IDirect3DDevice9 *dev9, ID3D11Device *dev11, unsigned size,
                      IDirect3DTexture9 **t9, ID3D11Texture2D **t11, std::string *why);
bool AliasExternal(const Link *link);
void Free(Link *&link);

// The hand-overs. With the shared fences (Gpu()): To11 queues the copies after everything Direct3D 9 has drawn so far
// and signals the fence Direct3D 11's context then waits for (queued there too); To9 signals the other from Direct3D
// 11's context (its work so far) and queues the copies behind a wait for it, before anything Direct3D 9 draws after.
// Neither waits on the CPU. Without them: Direct3D 9 is done (the caller waited for its event query) or Direct3D 11 is
// (its event query waited for), each returns once its copies are done on the GPU; a copy not done in 250 ms: false,
// and Busy() is true until it is (nothing is copied meanwhile: the caller's frame goes without). Null links are
// skipped.
bool To11(Link *const *links, int n, std::string *why);
bool To9(Link *const *links, int n, std::string *why);
bool Busy();                                   // a late copy still runs on DXVK's queue (CPU-waited hand-overs only)
void WaitLimit(double ms);                     // how long a copy is waited for (250 ms; gfx.cpp's MML_GFX_WAIT_MS)
double TakeMs();                               // the game thread's time in the hand-overs since the last call (ms)

struct HandoffTiming {
    unsigned links = 0, largestWidth = 0, largestHeight = 0;
    double total = 0, flush9 = 0, ringWait = 0, queueLock = 0, queueSubmit = 0, completionWait = 0;
    bool valid = false;
};
void SetHandoffTiming(bool enabled, bool reset);
HandoffTiming ReadHandoffTiming(bool to11, bool slowest);
HandoffTiming ReadHandoffGpuTiming(bool to11, bool slowest);

std::string Describe();                        // for gfx.state: the device, the copies, their time
} // namespace gfxvk
} // namespace host
