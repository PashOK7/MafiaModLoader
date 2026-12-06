#pragma once

// Shader programs for the native scope lens.
// Pixel shader 1.1 bytecode assembled with D3DAssemble. The comments are
// the corresponding assembly. The shader preserves the previous response
// above c1 and raises the threshold below it.
namespace reflection {

constexpr DWORD kShader[] = {
    0xffff0101,                                                    // ps_1_1
    0x42, 0xb00f0000,                                             // tex t0
    0x03, 0x801f0000, 0xb0e40000, 0xa0e40000,                     // sub_sat r0, t0, c0
    0x03, 0x801f0001, 0xb0e40000, 0xa0e40001,                     // sub_sat r1, t0, c1
    0x05, 0x800f0001, 0x80e40001, 0xa0e40003,                     // mul r1, r1, c3
    0x05, 0x810f0000, 0x80e40000, 0xa0e40002,                     // mul_x2 r0, r0, c2
    0x03, 0x800f0000, 0x80e40000, 0x80e40001,                     // sub r0, r0, r1
    0x05, 0x800f0000, 0x80e40000, 0x90e40000,                     // mul r0, r0, v0
    0xffff
};

constexpr DWORD kBlurShader[] = {
    0xffff0101,                                                    // ps_1_1
    0x42, 0xb00f0000,                                             // tex t0
    0x42, 0xb00f0001,                                             // tex t1
    0x42, 0xb00f0002,                                             // tex t2
    0x42, 0xb00f0003,                                             // tex t3
    0x05, 0x800f0000, 0xb0e40000, 0xa0e40000,                     // mul r0, t0, c0
    0x04, 0x800f0000, 0xb0e40001, 0xa0e40001, 0x80e40000,         // mad r0, t1, c1, r0
    0x04, 0x800f0000, 0xb0e40002, 0xa0e40001, 0x80e40000,         // mad r0, t2, c1, r0
    0x04, 0x800f0000, 0xb0e40003, 0xa0e40000, 0x80e40000,         // mad r0, t3, c0, r0
    0xffff
};

// Regular reflection plus wear-dependent scattering, lit by the same scene.
constexpr DWORD kGlassShader[] = {
    0xffff0101,                                                    // ps_1_1
    0x42, 0xb00f0000,                                             // tex t0
    0x42, 0xb00f0001,                                             // tex t1
    0x05, 0x800f0001, 0xb0e40001, 0xa0e40001,                     // mul r1, t1, c1
    0x02, 0x800f0001, 0x80e40001, 0xa0e40000,                     // add r1, r1, c0
    0x05, 0x800f0000, 0xb0e40000, 0x80e40001,                     // mul r0, t0, r1
    0xffff
};

constexpr DWORD kGhostShader[] = {
    0xffff0101,                                                    // ps_1_1
    0x42, 0xb00f0000,                                             // tex t0
    0x03, 0x801f0000, 0xb0e40000, 0xa0e40000,                     // sub_sat r0, t0, c0
    0x05, 0x800f0000, 0x80e40000, 0xa0e40001,                     // mul r0, r0, c1
    0x05, 0x800f0000, 0x80e40000, 0x90e40000,                     // mul r0, r0, v0
    0xffff
};

constexpr DWORD kFringeShader[] = {
    0xffff0101,                                                    // ps_1_1
    0x42, 0xb00f0000,                                             // tex t0
    0x42, 0xb00f0001,                                             // tex t1
    0x42, 0xb00f0002,                                             // tex t2
    0x05, 0x800f0000, 0xb0e40000, 0xa0e40000,                     // mul r0, t0, c0
    0x04, 0x800f0000, 0xb0e40001, 0xa0e40001, 0x80e40000,         // mad r0, t1, c1, r0
    0x04, 0x800f0000, 0xb0e40002, 0xa0e40002, 0x80e40000,         // mad r0, t2, c2, r0
    0x05, 0x80070000, 0x80e40000, 0x90e40000,                     // mul r0.rgb, r0, v0
    0x01, 0x80080000, 0x90ff0000,                                 // mov r0.a, v0.a
    0xffff
};

// Four bilinear taps pair the eight samples of a symmetric binomial kernel.
constexpr float kBlurOffsets[] = {-2.625f, -0.875f, 0.875f, 2.625f};
constexpr float kBlurWeights[][4] = {
    {0.0625f, 0.0625f, 0.0625f, 0.0625f},
    {0.4375f, 0.4375f, 0.4375f, 0.4375f}
};

constexpr float kOldFloor = 150.0f;
constexpr float kFloor = 184.0f;
constexpr float kJoin = 235.0f;
constexpr float kGain = (kJoin - kOldFloor) / (kJoin - kFloor);
constexpr float kConstants[][4] = {
    {kFloor / 255, kFloor / 255, kFloor / 255, kFloor / 255},
    {kJoin / 255, kJoin / 255, kJoin / 255, kJoin / 255},
    {kGain / 2, kGain / 2, kGain / 2, kGain / 2},
    {kGain - 1, kGain - 1, kGain - 1, kGain - 1}
};

} // namespace reflection
