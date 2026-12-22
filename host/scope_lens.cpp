#include "host.h"
#ifndef MML_ENGINE_PORT
#include "mml/game/game_build.h"
#else
#include "../ports/optics.h"
#endif
#include "scope_lens_d3d8.h"
#include "scope_lens_glass.h"
#include "scope_lens_shaders.h"
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <utility>

namespace host {
namespace {
using Microsoft::WRL::ComPtr;
using d3d8::Call;

constexpr int kSniperCamera = 5; // MmlGameCamera::mode
// G_IndicatorsClass::DrawAll guards the textured 2sight quad with CMP/JZ.
constexpr unsigned char kScopeTest10[] = {0x39, 0xBD, 0x98, 0x90, 0, 0, 0x74, 0x16};
constexpr unsigned char kScopeTest12[] = {0x39, 0xBD, 0x98, 0x40, 0, 0, 0x74, 0x19};
// EDX points to the 18 untextured TL vertices immediately before the reticle draw.
constexpr unsigned char kReticleDrawBytes[] = {0x6A, 0x01, 0x52, 0x8B, 0x08, 0x6A, 0x06, 0x6A, 0x03, 0x50, 0xFF, 0x51, 0x58};
constexpr unsigned kSegments = 96;
constexpr unsigned kRings = 32;
constexpr float kApertureRadius = 1.02f;
constexpr float kRimStart = 0.88f;
constexpr float kSightTravel = 0.16f; // The sight picture travels less than the field stop.
constexpr DWORD kVertexFormat = D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1;

struct Vertex {
    float x, y, z, rhw;
    DWORD color;
    float u, v;
};

struct BlurVertex {
    float x, y, z, rhw;
    float uv[8];
};

struct GlassVertex {
    Vertex scene;
    float u, v;
};
static_assert(sizeof(GlassVertex) == 36);

struct FringeVertex {
    Vertex red;
    float greenU, greenV, blueU, blueV;
};
static_assert(sizeof(FringeVertex) == 44);

struct SceneSample {
    float u, v, fringeU, fringeV;
};

struct TextureTarget {
    ComPtr<IUnknown> texture, surface;
};

struct WorldTarget {
    ComPtr<IUnknown> color, depth;
    D3DVIEWPORT9 viewport{};
};

MmlMod *g_owner;
bool g_hooked, g_scoped, g_maskReady, g_reticleReady, g_pendingSeat;
float g_distortion, g_rim, g_rimBlur, g_reflections, g_vignette;
float g_glassWear, g_eyeShadow;
float g_bevelLight, g_ghostLight, g_fringe;
struct EyeMotion {
    MmlVec3 anchor, tubeForward, lastEye, lastForward;
    ULONGLONG lastTick, entered;
    float x, y, tubeX, tubeY, seating;
} g_eyeMotion;
bool g_maskShaded;
float g_bevelShiftX, g_bevelShiftY;
float g_sightShiftX, g_sightShiftY;
float g_radius, g_sampleX = 1.0f;
uintptr_t g_reticle;
#ifdef MML_ENGINE_PORT
uintptr_t g_textureSite, g_reticleSite, g_vertexOffset;
#endif
void *g_device;
DWORD g_reflectionShader, g_blurShader, g_glassShader;
DWORD g_ghostShader, g_fringeShader;
d3d8::SurfaceDesc g_desc{};
ComPtr<IUnknown> g_sceneCopy;
ComPtr<IUnknown> g_copySurface;
ComPtr<IUnknown> g_glassMask;
TextureTarget g_filter[2];
UINT g_filterWidth, g_filterHeight;
std::array<Vertex, 1 + kRings * kSegments> g_vertices;
std::array<Vertex, 1 + kRings * kSegments> g_softRim;
std::array<Vertex, 1 + kRings * kSegments> g_mask;
std::array<Vertex, 1 + kRings * kSegments> g_bevel, g_ghost;
std::array<FringeVertex, 1 + kRings * kSegments> g_colorRim;
std::array<SceneSample, 1 + kRings * kSegments> g_sceneSamples;
std::array<float, kRings> g_maskRadii, g_maskAlpha;
std::array<float, kRings> g_frontMaskAlpha;
std::array<std::array<float, 2>, kSegments> g_directions;
std::array<WORD, (2 * kRings - 1) * kSegments * 3> g_indices;
unsigned g_draws, g_suppressed, g_reflectionDraws, g_reticleDraws, g_rimBlurDraws;
unsigned g_glassDraws, g_eyeDraws;
unsigned g_bevelDraws, g_ghostDraws, g_fringeDraws, g_entryDraws;
HRESULT g_result;
const char *g_stage = "idle";

void BuildIndices() {
    WORD *out = g_indices.data();
    for (unsigned segment = 0; segment < kSegments; ++segment) {
        const float theta = 6.28318530718f * segment / kSegments;
        g_directions[segment] = {std::cos(theta), std::sin(theta)};
        const unsigned next = (segment + 1) % kSegments;
        *out++ = 0;
        *out++ = WORD(1 + segment);
        *out++ = WORD(1 + next);
        for (unsigned ring = 1; ring < kRings; ++ring) {
            const unsigned inner = 1 + (ring - 1) * kSegments;
            const unsigned outer = inner + kSegments;
            *out++ = WORD(inner + segment);
            *out++ = WORD(outer + segment);
            *out++ = WORD(inner + next);
            *out++ = WORD(inner + next);
            *out++ = WORD(outer + segment);
            *out++ = WORD(outer + next);
        }
    }
}

float Smooth(float lo, float hi, float x) {
    const float t = std::clamp((x - lo) / (hi - lo), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

DWORD LightTint(float power, float red, float green, float blue) {
    return 0xFF000000 | (DWORD(power * red * 255.0f + 0.5f) << 16) |
           (DWORD(power * green * 255.0f + 0.5f) << 8) | DWORD(power * blue * 255.0f + 0.5f);
}

void BuildLens() {
    const float width = float(g_desc.width), height = float(g_desc.height);
    g_radius = std::min(width, height) * 0.472f;
    const float outsideFrame = std::hypot(width, height) * 0.5f / g_radius + 0.02f;
    const float centerX = width * 0.5f - 0.5f, centerY = height * 0.5f - 0.5f;
    const float sceneU = std::min(0.46f, 0.46f * std::min(width, height) * g_sampleX / width);
    const float sceneV = 0.46f * std::min(width, height) / height;
    g_vertices[0] = {centerX, centerY, 0.5f, 1.0f, 0xFFFFFFFF, 0.5f, 0.5f};
    g_softRim[0] = {centerX, centerY, 0.5f, 1.0f, 0x00FFFFFF, 0.5f, 0.5f};
    g_mask[0] = {centerX, centerY, 0.5f, 1.0f, 0, 0, 0};
    g_colorRim[0] = {g_softRim[0], 0.5f, 0.5f, 0.5f, 0.5f};
    g_bevel[0] = {centerX, centerY, 0.5f, 1.0f, 0, 0.5f, 0.5f};
    g_ghost[0] = {centerX + 0.14f * g_radius, centerY - 0.12f * g_radius, 0.5f, 1.0f,
                  LightTint(g_ghostLight, 1.0f, 1.0f, 1.0f), 0.5f, 0.5f};
    g_maskShaded = false;
    g_bevelShiftX = g_bevelShiftY = 0.0f;
    g_sightShiftX = g_sightShiftY = 0.0f;
    g_sceneSamples[0] = {0.5f, 0.5f, 0.0f, 0.0f};
    Vertex *out = g_vertices.data() + 1, *soft = g_softRim.data() + 1, *mask = g_mask.data() + 1;
    for (unsigned ring = 1; ring <= kRings; ++ring) {
        // Put half of the rings around the rim to resolve the narrow bend.
        const float r = ring <= 16 ? 0.86f * ring / 16 : 0.86f + (kApertureRadius - 0.86f) * (ring - 16) / 16;
        const float strength = Smooth(0.27f, 1.0f, r);
        const float curl = Smooth(kRimStart, 1.0f, r);
        const float sampleScale = 1.0f - g_distortion * strength * strength + g_rim * curl * curl;
        const DWORD shade = DWORD(255.0f * (1.0f - g_vignette * Smooth(0.57f, 1.0f, r)) + 0.5f);
        const DWORD color = 0xFF000000 | (shade * 0x010101);
        const DWORD softColor = (DWORD(255.0f * g_rimBlur * Smooth(kRimStart, 0.995f, r) + 0.5f) << 24) |
                                (shade * 0x010101);
        const float colorRamp = Smooth(0.89f, 0.986f, r);
        // Channel separation is specified in display pixels and fades into the glass.
        const float separation = g_fringe * 1.25f * height / 1080.0f * colorRamp;
        const DWORD fringeColor = g_rimBlur > 0.0f ? softColor :
                                  (DWORD(255.0f * colorRamp + 0.5f) << 24) | (shade * 0x010101);
        const float lip = Smooth(0.937f, 0.968f, r) * (1.0f - Smooth(0.966f, 0.998f, r));
        const DWORD bevelColor = LightTint(g_bevelLight * lip, 0.82f, 0.78f, 0.68f);
        const DWORD ghostColor = LightTint(g_ghostLight * (1.0f - Smooth(0.52f, 1.0f, r)), 1.0f, 1.0f, 1.0f);
        // Make the last ring inside the frame opaque before extending to its corners.
        const float maskRadius = ring < kRings - 1 ? r : (ring == kRings - 1 ? kApertureRadius : outsideFrame);
        const float wall = 0.22f * g_bevelLight * Smooth(0.969f, 0.995f, maskRadius);
        const float rimOpacity = 1.0f - (1.0f - wall) * (1.0f - 0.42f * Smooth(0.86f, 0.99f, maskRadius)) *
                                               (1.0f - Smooth(0.94f, 1.012f, maskRadius));
        g_maskRadii[ring - 1] = maskRadius;
        g_maskAlpha[ring - 1] = rimOpacity;
        g_frontMaskAlpha[ring - 1] = Smooth(0.82f, 1.035f, maskRadius);
        const DWORD black = DWORD(255.0f * rimOpacity + 0.5f) << 24;
        for (unsigned segment = 0; segment < kSegments; ++segment) {
            const auto &direction = g_directions[segment];
            const float x = g_radius * direction[0], y = g_radius * direction[1];
            const float dx = x * r, dy = y * r;
            const Vertex lens = {centerX + dx, centerY + dy, 0.5f, 1.0f, color,
                                 0.5f + dx * sampleScale * g_sampleX / width, 0.5f + dy * sampleScale / height};
            const unsigned index = 1 + (ring - 1) * kSegments + segment;
            const float du = direction[0] * separation * g_sampleX / width;
            const float dv = direction[1] * separation / height;
            g_sceneSamples[index] = {lens.u, lens.v, du, dv};
            g_colorRim[index] = {lens, lens.u, lens.v, lens.u - du, lens.v - dv};
            g_colorRim[index].red.color = fringeColor;
            g_colorRim[index].red.u += du;
            g_colorRim[index].red.v += dv;
            g_bevel[index] = {lens.x, lens.y, 0.5f, 1.0f, bevelColor,
                              0.5f + direction[0] * sceneU * 0.83f, 0.5f + direction[1] * sceneV * 0.83f};
            g_ghost[index] = {centerX + dx * 0.67f + 0.14f * g_radius,
                              centerY + dy * 0.67f - 0.12f * g_radius, 0.5f, 1.0f, ghostColor,
                              0.5f - direction[0] * r * sceneU, 0.5f - direction[1] * r * sceneV};
            *out++ = lens;
            *soft = lens;
            soft->color = softColor;
            ++soft;
            *mask++ = {centerX + x * maskRadius, centerY + y * maskRadius, 0.5f, 1.0f, black, 0, 0};
        }
    }
}

float Dot(MmlVec3 a, MmlVec3 b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

void EaseToward(MmlVec3 &current, MmlVec3 target, float t) {
    current.x += (target.x - current.x) * t;
    current.y += (target.y - current.y) * t;
    current.z += (target.z - current.z) * t;
}

void UpdateEyeMotion(const MmlRenderCamera *camera) {
    if (!camera || g_eyeShadow <= 0.0f) {
        g_eyeMotion = {};
        g_pendingSeat = false;
        return;
    }
    const ULONGLONG now = GetTickCount64();
    if (now == g_eyeMotion.lastTick) return;
    const float dt = float(now - g_eyeMotion.lastTick) * 0.001f;
    const MmlVec3 eye = camera->eye, forward = camera->fwd;
    const MmlVec3 deltaEye{eye.x - g_eyeMotion.lastEye.x, eye.y - g_eyeMotion.lastEye.y, eye.z - g_eyeMotion.lastEye.z};
    if (!g_eyeMotion.lastTick) {
        g_eyeMotion.anchor = eye;
        g_eyeMotion.tubeForward = forward;
        g_eyeMotion.entered = g_pendingSeat ? now : 0;
        g_pendingSeat = false;
    } else if (dt > 0.18f || Dot(deltaEye, deltaEye) > 2.25f || Dot(forward, g_eyeMotion.lastForward) < 0.90f) {
        // A cut snaps the anchor into place without replaying scope entry.
        g_eyeMotion.anchor = eye;
        g_eyeMotion.tubeForward = forward;
        g_eyeMotion.entered = 0;
    } else {
        EaseToward(g_eyeMotion.anchor, eye, 1.0f - std::exp(-dt / 0.15f));
        EaseToward(g_eyeMotion.tubeForward, forward, 1.0f - std::exp(-dt / 0.16f));
    }
    // Project the delayed optical axis into the current view. The entrance
    // pupil and the field stop have separate centers when the tube tilts.
    const float forwardPart = std::max(0.85f, Dot(g_eyeMotion.tubeForward, forward));
    const float yaw = Dot(g_eyeMotion.tubeForward, camera->right) / forwardPart;
    const float pitch = -Dot(g_eyeMotion.tubeForward, camera->up) / forwardPart;
    const float slip = std::hypot(yaw, pitch);
    const float lever = slip > 0.0007f ? 6.0f * (1.0f - 0.0007f / slip) : 0.0f;
    const float angleX = yaw * lever, angleY = pitch * lever;
    const MmlVec3 lag{g_eyeMotion.anchor.x - eye.x, g_eyeMotion.anchor.y - eye.y, g_eyeMotion.anchor.z - eye.z};
    const float x = angleX + Dot(lag, camera->right) * 1.6f;
    const float y = angleY - Dot(lag, camera->up) * 1.4f;
    const float length = std::hypot(x, y);
    // A soft limit retains sensitivity to slow tracking and rounds off fast sweeps.
    constexpr float maxOffset = 0.22f;
    const float strength = g_eyeShadow * maxOffset / std::hypot(maxOffset, length);
    g_eyeMotion.seating = g_eyeMotion.entered ?
        g_eyeShadow * (1.0f - Smooth(0.0f, 0.22f, float(now - g_eyeMotion.entered) * 0.001f)) : 0.0f;
    g_eyeMotion.x = x * strength - 0.14f * g_eyeMotion.seating;
    g_eyeMotion.y = y * strength + 0.10f * g_eyeMotion.seating;
    g_eyeMotion.tubeX = angleX * strength;
    g_eyeMotion.tubeY = angleY * strength;
    g_eyeMotion.lastEye = eye;
    g_eyeMotion.lastForward = forward;
    g_eyeMotion.lastTick = now;
}

void ShadeEyepiece() {
    const float length = std::hypot(g_eyeMotion.x, g_eyeMotion.y);
    const bool moving = length > 0.001f;
    if (!moving && !g_maskShaded) return;
    for (unsigned ring = 0; ring < kRings; ++ring) {
        const float radius = g_maskRadii[ring], alpha = g_maskAlpha[ring];
        if (radius < 0.52f || alpha >= 1.0f) continue;
        const float coaxial = g_frontMaskAlpha[ring];
        const float transmission = 1.0f - coaxial;
        const float strength = 0.86f + 0.14f * Smooth(kRimStart, 0.97f, radius);
        Vertex *out = g_mask.data() + 1 + ring * kSegments;
        for (const auto &direction : g_directions) {
            float opacity = alpha;
            if (moving) {
                const float dx = radius * direction[0] - g_eyeMotion.x;
                const float dy = radius * direction[1] - g_eyeMotion.y;
                const float displaced = std::sqrt(dx * dx + dy * dy) + 0.045f * g_eyeMotion.seating;
                // Normalize against the aligned transmission all the way to
                // the rim, so the displaced stop can close the remaining gap.
                const float front = Smooth(0.82f, 1.035f, displaced);
                const float shade = strength * std::clamp((front - coaxial) / transmission, 0.0f, 1.0f);
                opacity += (1.0f - alpha) * shade;
            }
            (out++)->color = DWORD(255.0f * opacity + 0.5f) << 24;
        }
    }
    g_maskShaded = moving;
}

void PositionBevel() {
    const float dx = g_eyeMotion.x * g_radius, dy = g_eyeMotion.y * g_radius;
    if (std::abs(dx - g_bevelShiftX) < 0.025f && std::abs(dy - g_bevelShiftY) < 0.025f) return;
    for (size_t i = 0; i < g_bevel.size(); ++i) {
        g_bevel[i].x = g_vertices[i].x + dx;
        g_bevel[i].y = g_vertices[i].y + dy;
    }
    g_bevelShiftX = dx;
    g_bevelShiftY = dy;
}

void PositionSight() {
    const float dx = std::round(g_eyeMotion.tubeX * g_radius * kSightTravel * 16.0f) / 16.0f;
    const float dy = std::round(g_eyeMotion.tubeY * g_radius * kSightTravel * 16.0f) / 16.0f;
    if (dx == g_sightShiftX && dy == g_sightShiftY) return;
    g_sightShiftX = dx;
    g_sightShiftY = dy;
    // Sample in the opposite direction to translate the picture inside the
    // fixed aperture. The reticle receives the same displacement in pixels.
    const float du = dx * g_sampleX / float(g_desc.width), dv = dy / float(g_desc.height);
    for (size_t i = 0; i < g_sceneSamples.size(); ++i) {
        const auto &sample = g_sceneSamples[i];
        const float u = sample.u - du, v = sample.v - dv;
        g_vertices[i].u = g_softRim[i].u = u;
        g_vertices[i].v = g_softRim[i].v = v;
        auto &fringe = g_colorRim[i];
        fringe.red.u = u + sample.fringeU;
        fringe.red.v = v + sample.fringeV;
        fringe.greenU = u;
        fringe.greenV = v;
        fringe.blueU = u - sample.fringeU;
        fringe.blueV = v - sample.fringeV;
    }
}

void ReleaseCopy() {
    if (g_reflectionShader) {
        Call(g_device, d3d8::DeletePixelShader, g_reflectionShader);
        g_reflectionShader = 0;
    }
    if (g_blurShader) {
        Call(g_device, d3d8::DeletePixelShader, g_blurShader);
        g_blurShader = 0;
    }
    if (g_glassShader) {
        Call(g_device, d3d8::DeletePixelShader, g_glassShader);
        g_glassShader = 0;
    }
    if (g_ghostShader) {
        Call(g_device, d3d8::DeletePixelShader, g_ghostShader);
        g_ghostShader = 0;
    }
    if (g_fringeShader) {
        Call(g_device, d3d8::DeletePixelShader, g_fringeShader);
        g_fringeShader = 0;
    }
    g_glassMask.Reset();
    for (auto &target : g_filter) target = {};
    g_copySurface.Reset();
    g_sceneCopy.Reset();
    g_device = nullptr;
}

HRESULT EnsureCopy(void *device, const d3d8::SurfaceDesc &desc, float sampleX) {
    if (device == g_device && desc.width == g_desc.width && desc.height == g_desc.height &&
        desc.format == g_desc.format) {
        if (std::abs(sampleX - g_sampleX) > 0.001f) {
            g_sampleX = sampleX;
            BuildLens();
        }
        return S_OK;
    }
    ReleaseCopy();
    HRESULT result = Call(device, d3d8::CreateTexture, desc.width, desc.height, 1u, DWORD(D3DUSAGE_RENDERTARGET),
                          desc.format, D3DPOOL_DEFAULT, g_sceneCopy.GetAddressOf());
    if (SUCCEEDED(result)) result = Call(g_sceneCopy.Get(), d3d8::GetSurfaceLevel, 0u, g_copySurface.GetAddressOf());
    if (FAILED(result)) {
        ReleaseCopy();
        return result;
    }
    g_device = device;
    g_desc = desc;
    g_sampleX = sampleX;
    BuildLens();
    return S_OK;
}

template <class T>
HRESULT DrawMesh(void *device, const T *vertices) {
    return Call(device, d3d8::DrawIndexedPrimitiveUP, D3DPT_TRIANGLELIST, 0u, UINT(g_vertices.size()),
                UINT(g_indices.size() / 3), g_indices.data(), D3DFMT_INDEX16, vertices, UINT(sizeof(T)));
}

HRESULT SetSampler(void *device, DWORD stage) {
    const DWORD states[][2] = {
        {D3DTSS_TEXCOORDINDEX, stage}, {D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE},
        {d3d8::AddressU, D3DTADDRESS_CLAMP}, {d3d8::AddressV, D3DTADDRESS_CLAMP},
        {d3d8::MagFilter, D3DTEXF_LINEAR}, {d3d8::MinFilter, D3DTEXF_LINEAR}, {d3d8::MipFilter, D3DTEXF_NONE}
    };
    for (const auto &state : states) {
        if (HRESULT hr = Call(device, d3d8::SetTextureStageState, stage, state[0], state[1]); FAILED(hr)) return hr;
    }
    return S_OK;
}

HRESULT DrawLens(void *device) {
    if (HRESULT hr = Call(device, d3d8::SetVertexShader, kVertexFormat); FAILED(hr)) return hr;
    if (HRESULT hr = Call(device, d3d8::SetPixelShader, DWORD(0)); FAILED(hr)) return hr;
    if (HRESULT hr = Call(device, d3d8::SetTexture, 0u, g_sceneCopy.Get()); FAILED(hr)) return hr;
    const DWORD renderStates[][2] = {
        {D3DRS_ZENABLE, FALSE}, {D3DRS_ZWRITEENABLE, FALSE}, {D3DRS_STENCILENABLE, FALSE},
        {D3DRS_ALPHATESTENABLE, FALSE}, {D3DRS_FOGENABLE, FALSE}, {D3DRS_LIGHTING, FALSE},
        {D3DRS_CULLMODE, D3DCULL_NONE}, {D3DRS_FILLMODE, D3DFILL_SOLID}, {D3DRS_SHADEMODE, D3DSHADE_GOURAUD},
        {D3DRS_COLORWRITEENABLE, 15}, {D3DRS_CLIPPLANEENABLE, 0}, {D3DRS_WRAP0, 0},
        {D3DRS_ALPHABLENDENABLE, TRUE}, {D3DRS_SRCBLEND, D3DBLEND_SRCALPHA},
        {D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA}, {D3DRS_BLENDOP, D3DBLENDOP_ADD}
    };
    for (const auto &state : renderStates) {
        if (HRESULT hr = Call(device, d3d8::SetRenderState, state[0], state[1]); FAILED(hr)) return hr;
    }
    const DWORD textureStates[][2] = {
        {D3DTSS_COLOROP, D3DTOP_MODULATE}, {D3DTSS_COLORARG1, D3DTA_TEXTURE}, {D3DTSS_COLORARG2, D3DTA_DIFFUSE},
        {D3DTSS_ALPHAOP, D3DTOP_SELECTARG1}, {D3DTSS_ALPHAARG1, D3DTA_DIFFUSE}, {D3DTSS_RESULTARG, D3DTA_CURRENT}
    };
    for (const auto &state : textureStates) {
        if (HRESULT hr = Call(device, d3d8::SetTextureStageState, 0u, state[0], state[1]); FAILED(hr)) return hr;
    }
    if (HRESULT hr = SetSampler(device, 0); FAILED(hr)) return hr;
    if (HRESULT hr = Call(device, d3d8::SetTextureStageState, 1u, D3DTSS_COLOROP, D3DTOP_DISABLE); FAILED(hr)) return hr;
    return DrawMesh(device, g_vertices.data());
}

HRESULT EnsureFilter(void *device) {
    if (g_filter[1].surface) return S_OK;
    g_filterWidth = (g_desc.width + 1) / 2;
    g_filterHeight = (g_desc.height + 1) / 2;
    TextureTarget targets[2];
    for (auto &target : targets) {
        HRESULT hr = Call(device, d3d8::CreateTexture, g_filterWidth, g_filterHeight, 1u,
                          DWORD(D3DUSAGE_RENDERTARGET), D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT, target.texture.GetAddressOf());
        if (FAILED(hr)) return hr;
        hr = Call(target.texture.Get(), d3d8::GetSurfaceLevel, 0u, target.surface.GetAddressOf());
        if (FAILED(hr)) return hr;
    }
    const HRESULT hr = Call(device, d3d8::CreatePixelShader, reflection::kBlurShader, &g_blurShader);
    if (FAILED(hr)) return hr;
    g_filter[0] = std::move(targets[0]);
    g_filter[1] = std::move(targets[1]);
    return S_OK;
}

HRESULT SelectTarget(void *device, IUnknown *color, IUnknown *depth, const D3DVIEWPORT9 &viewport) {
    HRESULT unbind = S_OK;
    for (DWORD stage = 0; stage < 4; ++stage) {
        // A ping-pong texture may still be bound for sampling from the previous pass.
        if (HRESULT hr = Call(device, d3d8::SetTexture, stage, static_cast<IUnknown *>(nullptr)); FAILED(hr)) unbind = hr;
    }
    if (HRESULT hr = Call(device, d3d8::SetRenderTarget, color, depth); FAILED(hr)) return hr;
    if (HRESULT hr = Call(device, d3d8::SetViewport, &viewport); FAILED(hr)) return hr;
    return unbind;
}

HRESULT SelectFilterTarget(void *device, const TextureTarget &target) {
    const D3DVIEWPORT9 view{0, 0, g_filterWidth, g_filterHeight, 0.0f, 1.0f};
    return SelectTarget(device, target.surface.Get(), nullptr, view);
}

HRESULT BlurPass(void *device, const TextureTarget &target, IUnknown *source, float du, float dv) {
    if (HRESULT hr = SelectFilterTarget(device, target); FAILED(hr)) return hr;
    if (HRESULT hr = Call(device, d3d8::SetVertexShader, DWORD(D3DFVF_XYZRHW | D3DFVF_TEX4)); FAILED(hr)) return hr;
    if (HRESULT hr = Call(device, d3d8::SetPixelShader, g_blurShader); FAILED(hr)) return hr;
    if (HRESULT hr = Call(device, d3d8::SetPixelShaderConstant, 0u, reflection::kBlurWeights, 2u); FAILED(hr)) return hr;
    for (DWORD stage = 0; stage < 4; ++stage) {
        if (HRESULT hr = Call(device, d3d8::SetTexture, stage, source); FAILED(hr)) return hr;
    }
    BlurVertex quad[4]{};
    for (unsigned corner = 0; corner < 4; ++corner) {
        const float u = float(corner % 2), v = float(corner / 2);
        auto &vertex = quad[corner];
        vertex.x = u * g_filterWidth - 0.5f;
        vertex.y = v * g_filterHeight - 0.5f;
        vertex.z = 0.5f;
        vertex.rhw = 1.0f;
        for (unsigned tap = 0; tap < 4; ++tap) {
            vertex.uv[2 * tap] = u + du * reflection::kBlurOffsets[tap];
            vertex.uv[2 * tap + 1] = v + dv * reflection::kBlurOffsets[tap];
        }
    }
    return Call(device, d3d8::DrawPrimitiveUP, D3DPT_TRIANGLESTRIP, 2u, quad, UINT(sizeof(BlurVertex)));
}

HRESULT ExtractHighlights(void *device) {
    if (HRESULT hr = SelectFilterTarget(device, g_filter[0]); FAILED(hr)) return hr;
    if (!g_reflectionShader) {
        const HRESULT hr = Call(device, d3d8::CreatePixelShader, reflection::kShader, &g_reflectionShader);
        if (FAILED(hr)) return hr;
    }
    if (HRESULT hr = Call(device, d3d8::SetVertexShader, kVertexFormat); FAILED(hr)) return hr;
    if (HRESULT hr = Call(device, d3d8::SetTexture, 0u, g_sceneCopy.Get()); FAILED(hr)) return hr;
    if (HRESULT hr = Call(device, d3d8::SetPixelShader, g_reflectionShader); FAILED(hr)) return hr;
    if (HRESULT hr = Call(device, d3d8::SetPixelShaderConstant, 0u, reflection::kConstants, 4u); FAILED(hr)) return hr;
    const float right = float(g_filterWidth) - 0.5f, bottom = float(g_filterHeight) - 0.5f;
    const Vertex quad[] = {
        {-0.5f, -0.5f, 0.5f, 1.0f, 0xFFFFFFFF, 0, 0}, {right, -0.5f, 0.5f, 1.0f, 0xFFFFFFFF, 1, 0},
        {-0.5f, bottom, 0.5f, 1.0f, 0xFFFFFFFF, 0, 1}, {right, bottom, 0.5f, 1.0f, 0xFFFFFFFF, 1, 1}
    };
    return Call(device, d3d8::DrawPrimitiveUP, D3DPT_TRIANGLESTRIP, 2u, quad, UINT(sizeof(Vertex)));
}

HRESULT FilterScene(void *device, const WorldTarget &world, bool highlights) {
    if (HRESULT hr = EnsureFilter(device); FAILED(hr)) return hr;
    for (DWORD stage = 1; stage < 4; ++stage) {
        if (HRESULT hr = SetSampler(device, stage); FAILED(hr)) return hr;
    }
    if (HRESULT hr = Call(device, d3d8::SetRenderState, D3DRS_ALPHABLENDENABLE, DWORD(FALSE)); FAILED(hr)) return hr;
    const float pixelScale = std::max(0.65f, float(g_desc.height) / 720.0f);
    HRESULT hr;
    if (highlights) {
        hr = ExtractHighlights(device);
        // Each wider pass starts from the already filtered image. This fills the gaps
        // between the distant taps that were visible with the old nine-copy reflection.
        for (float spacing : {1.0f, 2.0f, 4.0f}) {
            if (FAILED(hr)) break;
            hr = BlurPass(device, g_filter[1], g_filter[0].texture.Get(), spacing * pixelScale / g_filterWidth, 0);
            if (SUCCEEDED(hr)) hr = BlurPass(device, g_filter[0], g_filter[1].texture.Get(), 0, spacing * pixelScale / g_filterHeight);
        }
    } else {
        hr = BlurPass(device, g_filter[0], g_sceneCopy.Get(), 2.0f * pixelScale / g_desc.width, 0);
        if (SUCCEEDED(hr)) hr = BlurPass(device, g_filter[1], g_filter[0].texture.Get(), 0, pixelScale / g_filterHeight);
    }
    const HRESULT restore = SelectTarget(device, world.color.Get(), world.depth.Get(), world.viewport);
    if (FAILED(restore)) return restore;
    const HRESULT blend = Call(device, d3d8::SetRenderState, D3DRS_ALPHABLENDENABLE, DWORD(TRUE));
    return FAILED(hr) ? hr : blend;
}

HRESULT DrawFringe(void *device, IUnknown *texture) {
    if (!g_fringeShader) {
        if (HRESULT hr = Call(device, d3d8::CreatePixelShader, reflection::kFringeShader, &g_fringeShader); FAILED(hr)) return hr;
    }
    if (HRESULT hr = Call(device, d3d8::SetVertexShader, DWORD(D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX3)); FAILED(hr)) return hr;
    if (HRESULT hr = Call(device, d3d8::SetPixelShader, g_fringeShader); FAILED(hr)) return hr;
    const float channels[][4] = {{1, 0, 0, 0}, {0, 1, 0, 1}, {0, 0, 1, 0}};
    if (HRESULT hr = Call(device, d3d8::SetPixelShaderConstant, 0u, channels, 3u); FAILED(hr)) return hr;
    for (DWORD stage = 0; stage < 3; ++stage) {
        if (HRESULT hr = SetSampler(device, stage); FAILED(hr)) return hr;
        if (HRESULT hr = Call(device, d3d8::SetTexture, stage, texture); FAILED(hr)) return hr;
    }
    const HRESULT hr = DrawMesh(device, g_colorRim.data());
    if (SUCCEEDED(hr)) ++g_fringeDraws;
    return hr;
}

HRESULT DrawSoftRim(void *device, const WorldTarget &world) {
    IUnknown *texture = g_sceneCopy.Get();
    if (g_rimBlur > 0.0f) {
        if (HRESULT hr = FilterScene(device, world, false); FAILED(hr)) return hr;
        texture = g_filter[1].texture.Get();
    }
    if (g_fringe > 0.0f) {
        const HRESULT hr = DrawFringe(device, texture);
        if (SUCCEEDED(hr) && g_rimBlur > 0.0f) ++g_rimBlurDraws;
        return hr;
    }
    if (HRESULT hr = Call(device, d3d8::SetVertexShader, kVertexFormat); FAILED(hr)) return hr;
    if (HRESULT hr = Call(device, d3d8::SetPixelShader, DWORD(0)); FAILED(hr)) return hr;
    if (HRESULT hr = Call(device, d3d8::SetTexture, 0u, texture); FAILED(hr)) return hr;
    const HRESULT hr = DrawMesh(device, g_softRim.data());
    if (SUCCEEDED(hr)) ++g_rimBlurDraws;
    return hr;
}

HRESULT EnsureGlass(void *device) {
    if (g_glassMask) return S_OK;
    ComPtr<IUnknown> texture;
    HRESULT hr = Call(device, d3d8::CreateTexture, UINT(glass::kSize), UINT(glass::kSize), 1u,
                      DWORD(0), D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, texture.GetAddressOf());
    if (FAILED(hr)) return hr;
    D3DLOCKED_RECT lock{};
    hr = Call(texture.Get(), d3d8::LockRect, 0u, &lock, static_cast<const RECT *>(nullptr), DWORD(0));
    if (FAILED(hr)) return hr;
    glass::Fill(lock.pBits, lock.Pitch);
    hr = Call(texture.Get(), d3d8::UnlockRect, 0u);
    if (FAILED(hr)) return hr;
    hr = Call(device, d3d8::CreatePixelShader, reflection::kGlassShader, &g_glassShader);
    if (SUCCEEDED(hr)) g_glassMask = std::move(texture);
    return hr;
}

HRESULT DrawGlassWear(void *device, const Vertex (&quad)[4]) {
    if (HRESULT hr = EnsureGlass(device); FAILED(hr)) return hr;
    if (HRESULT hr = Call(device, d3d8::SetVertexShader, DWORD(D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX2)); FAILED(hr)) return hr;
    if (HRESULT hr = Call(device, d3d8::SetPixelShader, g_glassShader); FAILED(hr)) return hr;
    if (HRESULT hr = Call(device, d3d8::SetTexture, 1u, g_glassMask.Get()); FAILED(hr)) return hr;
    const float base = std::round(g_reflections * 255.0f) / 255.0f;
    const float constants[][4] = {
        {base, base, base, base},
        {g_glassWear, g_glassWear, g_glassWear, g_glassWear}
    };
    if (HRESULT hr = Call(device, d3d8::SetPixelShaderConstant, 0u, constants, 2u); FAILED(hr)) return hr;
    const GlassVertex vertices[] = {{quad[0], 0, 0}, {quad[1], 1, 0}, {quad[2], 0, 1}, {quad[3], 1, 1}};
    const HRESULT hr = Call(device, d3d8::DrawPrimitiveUP, D3DPT_TRIANGLESTRIP, 2u, vertices, UINT(sizeof(GlassVertex)));
    if (SUCCEEDED(hr)) ++g_glassDraws;
    return hr;
}

HRESULT DrawReflections(void *device, const WorldTarget &world) {
    if (HRESULT hr = FilterScene(device, world, true); FAILED(hr)) return hr;
    if (HRESULT hr = Call(device, d3d8::SetVertexShader, kVertexFormat); FAILED(hr)) return hr;
    if (HRESULT hr = Call(device, d3d8::SetPixelShader, DWORD(0)); FAILED(hr)) return hr;
    if (HRESULT hr = Call(device, d3d8::SetTexture, 0u, g_filter[0].texture.Get()); FAILED(hr)) return hr;
    // Screen blend: destination + reflection * (1 - destination).
    if (HRESULT hr = Call(device, d3d8::SetRenderState, D3DRS_SRCBLEND, DWORD(D3DBLEND_INVDESTCOLOR)); FAILED(hr)) return hr;
    if (HRESULT hr = Call(device, d3d8::SetRenderState, D3DRS_DESTBLEND, DWORD(D3DBLEND_ONE)); FAILED(hr)) return hr;

    const float width = float(g_desc.width), height = float(g_desc.height);
    const float span = g_radius * kApertureRadius;
    const float left = width * 0.5f - 0.5f - span, right = left + 2.0f * span;
    const float top = height * 0.5f - 0.5f - span, bottom = top + 2.0f * span;
    // Fit the mirror image to the circular aperture inside the filtered source.
    const float uvX = std::min(0.46f, 0.46f * std::min(width, height) / width * g_sampleX);
    const float uvY = 0.46f * std::min(width, height) / height;
    const DWORD rgb = 0xFF000000 | (DWORD(g_reflections * 255.0f + 0.5f) * 0x010101);
    const Vertex quad[] = {
        {left, top, 0.5f, 1.0f, rgb, 0.5f + uvX, 0.5f + uvY},
        {right, top, 0.5f, 1.0f, rgb, 0.5f - uvX, 0.5f + uvY},
        {left, bottom, 0.5f, 1.0f, rgb, 0.5f + uvX, 0.5f - uvY},
        {right, bottom, 0.5f, 1.0f, rgb, 0.5f - uvX, 0.5f - uvY}
    };
    const HRESULT hr = g_glassWear > 0.0f ? DrawGlassWear(device, quad) :
                       Call(device, d3d8::DrawPrimitiveUP, D3DPT_TRIANGLESTRIP, 2u, quad, UINT(sizeof(Vertex)));
    if (SUCCEEDED(hr) && g_reflections > 0.0f) ++g_reflectionDraws;
    if (FAILED(hr)) return hr;
    if (HRESULT restore = Call(device, d3d8::SetVertexShader, kVertexFormat); FAILED(restore)) return restore;
    if (g_ghostLight > 0.0f) {
        if (!g_ghostShader) {
            if (HRESULT create = Call(device, d3d8::CreatePixelShader, reflection::kGhostShader, &g_ghostShader); FAILED(create))
                return create;
        }
        if (HRESULT set = Call(device, d3d8::SetPixelShader, g_ghostShader); FAILED(set)) return set;
        const float constants[][4] = {{0.11f, 0.11f, 0.11f, 0.11f}, {0.64f, 0.80f, 1.0f, 1.0f}};
        if (HRESULT set = Call(device, d3d8::SetPixelShaderConstant, 0u, constants, 2u); FAILED(set)) return set;
        if (HRESULT draw = DrawMesh(device, g_ghost.data()); FAILED(draw)) return draw;
        ++g_ghostDraws;
    }
    if (g_bevelLight > 0.0f) {
        if (HRESULT set = Call(device, d3d8::SetPixelShader, DWORD(0)); FAILED(set)) return set;
        PositionBevel();
        if (HRESULT draw = DrawMesh(device, g_bevel.data()); FAILED(draw)) return draw;
        ++g_bevelDraws;
    }
    return S_OK;
}

HRESULT DrawMask(void *device) {
    if (HRESULT hr = Call(device, d3d8::SetPixelShader, DWORD(0)); FAILED(hr)) return hr;
    if (HRESULT hr = Call(device, d3d8::SetRenderState, D3DRS_SRCBLEND, DWORD(D3DBLEND_SRCALPHA)); FAILED(hr)) return hr;
    if (HRESULT hr = Call(device, d3d8::SetRenderState, D3DRS_DESTBLEND, DWORD(D3DBLEND_INVSRCALPHA)); FAILED(hr)) return hr;
    if (HRESULT hr = Call(device, d3d8::SetTextureStageState, 1u, D3DTSS_COLOROP, D3DTOP_DISABLE); FAILED(hr)) return hr;
    if (HRESULT hr = Call(device, d3d8::SetTextureStageState, 0u, D3DTSS_COLOROP, D3DTOP_SELECTARG1); FAILED(hr)) return hr;
    if (HRESULT hr = Call(device, d3d8::SetTextureStageState, 0u, D3DTSS_COLORARG1, DWORD(D3DTA_DIFFUSE)); FAILED(hr)) return hr;
    ShadeEyepiece();
    const HRESULT hr = DrawMesh(device, g_mask.data());
    if (SUCCEEDED(hr) && g_maskShaded) {
        ++g_eyeDraws;
        if (g_eyeMotion.seating > 0.01f) ++g_entryDraws;
    }
    return hr;
}

float ProjectionCorrection(const d3d8::SurfaceDesc &desc, const MmlRenderCamera &camera) {
    if (camera.proj[5] == 0.0f) return 1.0f;
    const float scale = std::abs(camera.proj[0] / camera.proj[5]) * float(desc.width) / float(desc.height);
    return std::isfinite(scale) && scale > 0.25f && scale < 4.0f ? scale : 1.0f;
}

void Render(void *device) {
    WorldTarget world;
    d3d8::SurfaceDesc desc{};
    g_stage = "render_target";
    g_result = Call(device, d3d8::GetRenderTarget, world.color.GetAddressOf());
    if (FAILED(g_result)) return;
    g_result = Call(world.color.Get(), d3d8::GetDesc, &desc);
    if (FAILED(g_result)) return;
    g_result = Call(device, d3d8::GetDepthStencilSurface, world.depth.GetAddressOf());
    if (FAILED(g_result) && g_result != D3DERR_NOTFOUND) return;
    g_result = Call(device, d3d8::GetViewport, &world.viewport);
    if (FAILED(g_result)) return;
    MmlRenderCamera camera{sizeof camera};
    const bool hasCamera = RenderCamera(&camera) != 0;
    UpdateEyeMotion(hasCamera ? &camera : nullptr);
    g_stage = "create_texture";
    g_result = EnsureCopy(device, desc, hasCamera ? ProjectionCorrection(desc, camera) : 1.0f);
    if (FAILED(g_result)) return;
    PositionSight();
    g_stage = "copy_scene";
    g_result = Call(device, d3d8::CopyRects, world.color.Get(), static_cast<const RECT *>(nullptr), 0u,
                    g_copySurface.Get(), static_cast<const POINT *>(nullptr));
    if (FAILED(g_result)) return;

    g_stage = "save_states";
    d3d8::StateBlock saved(device);
    g_result = saved.result;
    if (FAILED(g_result)) return;
    g_stage = "draw_lens";
    g_result = DrawLens(device);
    if (SUCCEEDED(g_result) && (g_rimBlur > 0 || g_fringe > 0)) {
        g_stage = "draw_soft_rim";
        g_result = DrawSoftRim(device, world);
    }
    if (SUCCEEDED(g_result) && (g_reflections > 0 || g_glassWear > 0 || g_ghostLight > 0 || g_bevelLight > 0)) {
        g_stage = "draw_reflections";
        g_result = DrawReflections(device, world);
    }
    if (SUCCEEDED(g_result)) {
        g_stage = "draw_mask";
        g_result = DrawMask(device);
    }
    const HRESULT restore = saved.Restore();
    if (FAILED(restore)) {
        g_stage = "restore_states";
        g_result = restore;
    }
    if (SUCCEEDED(g_result)) {
        ++g_draws;
        g_stage = "drawn";
        g_maskReady = true;
    }
}

void SkipBakedTexture(MmlMidContext *ctx, void *) {
    if (!g_owner || !g_maskReady) return;
    g_maskReady = false;
    g_reticleReady = true;
    ++g_suppressed;
#ifdef _WIN64
    reinterpret_cast<MmlMidContext64 *>(ctx)->rip = g_reticle;
#else
    ctx->eip = uint32_t(g_reticle);
#endif
}

void PositionReticle(MmlMidContext *ctx, void *) {
    if (!g_owner || !g_reticleReady) return;
    g_reticleReady = false;
#ifdef _WIN64
    const auto &native = *reinterpret_cast<MmlMidContext64 *>(ctx);
    if (native.r9 != native.rbp + g_vertexOffset) return;
    auto *vertices = reinterpret_cast<unsigned char *>(native.r9);
#else
    if (ctx->edx != ctx->esp + game::Exe().hudScopeVertexStack) return;
    auto *vertices = reinterpret_cast<unsigned char *>(ctx->edx);
#endif
    const float width = float(g_desc.width), height = float(g_desc.height);
    const float center = width * 0.5f;
    const float scale = std::min(width, height) * (4.0f / 3.0f) / width;

    for (unsigned i = 0; i < 18; ++i) {
        unsigned char *vertex = vertices + i * 32;
        float xy[2];
        std::memcpy(xy, vertex, sizeof xy);
        xy[0] = center + (xy[0] - center) * scale + g_sightShiftX;
        xy[1] += g_sightShiftY;
        std::memcpy(vertex, xy, sizeof xy);
    }
    ++g_reticleDraws;
}

template <size_t N>
bool Matches(uintptr_t at, const unsigned char (&expected)[N]) {
    unsigned char actual[N];
    return MemRead(at, actual, N) && std::equal(std::begin(actual), std::end(actual), std::begin(expected));
}

bool InstallHooks(std::string *error) {
    if (g_hooked) return true;
#ifdef MML_ENGINE_PORT
    if (!g_textureSite || !g_reticleSite || !g_reticle) { *error = "unbound sight"; return false; }
    if (!HookMid(nullptr, g_textureSite, SkipBakedTexture, nullptr, error)) return false;
    if (!HookMid(nullptr, g_reticleSite, PositionReticle, nullptr, error)) {
        HookRemove(nullptr, g_textureSite);
        return false;
    }
#else
    if (!game::g_exe) { *error = "unsupported game build"; return false; }
    const auto &exe = game::Exe();
    const bool is10 = &exe == &game::kExe10;
    if (!Matches(exe.hudScopeTexture, is10 ? kScopeTest10 : kScopeTest12) ||
        !Matches(exe.hudScopeReticle, kReticleDrawBytes)) {
        *error = "the native scope renderer differs from the verified draw sites";
        return false;
    }
    g_reticle = exe.hudScopeContinue;
    if (!HookMid(nullptr, exe.hudScopeTexture, SkipBakedTexture, nullptr, error)) return false;
    if (!HookMid(nullptr, exe.hudScopeReticle, PositionReticle, nullptr, error)) {
        HookRemove(nullptr, exe.hudScopeTexture);
        return false;
    }
#endif
    BuildIndices();
    g_hooked = true;
    return true;
}
} // namespace

#ifdef MML_ENGINE_PORT
bool ScopeLensBind(void *texture, void *next, void *reticle, size_t vertices) {
    if (!texture || !next || !reticle || !vertices || vertices > 0x1000 || g_hooked) return false;
    g_textureSite = reinterpret_cast<uintptr_t>(texture);
    g_reticle = reinterpret_cast<uintptr_t>(next);
    g_reticleSite = reinterpret_cast<uintptr_t>(reticle);
    g_vertexOffset = vertices;
    return true;
}
bool ScopeLensReady() { return g_textureSite && g_reticle && g_reticleSite; }
#endif

MmlMod *ScopeLensOwner() { return g_owner; }

void ScopeLensEvent(const MmlEvent *ev, void *) {
    if (ev->type == MML_EVENT_RENDER_BEGIN) {
        g_maskReady = false;
        g_reticleReady = false;
        return;
    }
    if (ev->type == MML_EVENT_DEVICE_RESET_BEGIN || ev->type == MML_EVENT_MISSION_CLOSE) {
        g_maskReady = false;
        g_reticleReady = false;
        if (ev->type == MML_EVENT_MISSION_CLOSE) g_scoped = false;
        g_eyeMotion = {};
        g_pendingSeat = false;
        ReleaseCopy();
        return;
    }
    const int mission = MissionState();
    const bool wasScoped = g_scoped;
    g_scoped = false;
    MmlGameCamera camera{sizeof camera};
    if (ev->world && ev->device && (mission == MML_MISSION_RUNNING || mission == MML_MISSION_PAUSED))
        g_scoped = GameCamera(&camera) && camera.mode == kSniperCamera;
    if (g_scoped) {
        if (!wasScoped) g_pendingSeat = true;
        Render(ev->device);
    } else {
        g_eyeMotion = {};
        g_pendingSeat = false;
    }
}

bool ScopeLensSet(MmlMod *owner, const MmlScopeLensSettings *s, std::string *error) {
    if (!s) {
        ScopeLensModGone(owner);
        return true;
    }
    if (g_owner && g_owner != owner) { *error = "another mod owns the scope lens"; return false; }
    if (s->size < sizeof *s) { *error = "invalid settings size"; return false; }
    const float values[] = {s->distortion, s->rim, s->rim_blur, s->reflections, s->vignette,
                            s->glass_wear, s->eye_shadow, s->bevel, s->ghost, s->fringe};
    for (const float v : values)
        if (!std::isfinite(v)) { *error = "settings must be finite"; return false; }
    if (!InstallHooks(error)) return false;
    g_owner = owner;
    g_distortion = std::clamp(s->distortion, 0.0f, 0.25f);
    g_rim = std::clamp(s->rim, 0.0f, 0.16f);
    g_rimBlur = std::clamp(s->rim_blur, 0.0f, 1.0f);
    g_reflections = std::clamp(s->reflections, 0.0f, 0.8f);
    g_vignette = std::clamp(s->vignette, 0.0f, 0.35f);
    g_glassWear = std::clamp(s->glass_wear, 0.0f, 1.0f);
    g_eyeShadow = std::clamp(s->eye_shadow, 0.0f, 1.0f);
    g_bevelLight = std::clamp(s->bevel, 0.0f, 1.0f);
    g_ghostLight = std::clamp(s->ghost, 0.0f, 1.0f);
    g_fringe = std::clamp(s->fringe, 0.0f, 1.0f);
    if (g_sceneCopy) BuildLens();
    return true;
}

bool ScopeLensState(MmlMod *owner, MmlScopeLensState *out) {
    if (g_owner != owner || !out || out->size < sizeof *out) return false;
    *out = {sizeof *out, g_scoped, g_desc.width, g_desc.height, uint32_t(g_result),
            g_radius, g_sampleX, g_eyeMotion.seating,
            {g_eyeMotion.x, g_eyeMotion.y}, {g_eyeMotion.tubeX, g_eyeMotion.tubeY}, {g_sightShiftX, g_sightShiftY},
            g_draws, g_suppressed, g_reticleDraws, g_rimBlurDraws, g_reflectionDraws,
            g_glassDraws, g_eyeDraws, g_bevelDraws, g_ghostDraws, g_fringeDraws, g_entryDraws, {}};
    snprintf(out->stage, sizeof out->stage, "%s", g_stage);
    return true;
}

void ScopeLensModGone(MmlMod *owner) {
    if (g_owner != owner) return;
    g_owner = nullptr;
    g_scoped = g_maskReady = g_reticleReady = g_pendingSeat = g_maskShaded = false;
    g_desc = {};
    g_eyeMotion = {};
    g_radius = g_sightShiftX = g_sightShiftY = 0;
    g_sampleX = 1.0f;
    g_draws = g_suppressed = g_reticleDraws = g_rimBlurDraws = g_reflectionDraws = 0;
    g_glassDraws = g_eyeDraws = g_bevelDraws = g_ghostDraws = g_fringeDraws = g_entryDraws = 0;
    g_stage = "idle";
    g_result = S_OK;
    ReleaseCopy();
}
} // namespace host
