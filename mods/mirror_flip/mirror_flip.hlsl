// mirror_flip: the frame, mirrored left to right for one phase of the cycle.
#include "mml/gfx/frame.hlsli"

cbuffer MirrorFlip : register(b1) {
    float g_mirror;   // 1: draw the frame mirrored, 0: as it is
    float3 _pad;
}

float4 PsMirror(float4 pos : SV_Position) : SV_Target {
    float2 pixel = pos.xy;
    float u = (g_mirror > 0.5) ? (g_size.x - 1.0 - pixel.x) : pixel.x;
    float2 uv = float2(u, pixel.y) * g_size.zw;
    return float4(g_sceneColor.SampleLevel(g_point, uv, 0).rgb, 1.0);
}
