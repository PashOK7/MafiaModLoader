#pragma once
#include <cstdint>
extern "C" __declspec(dllimport) uint32_t __stdcall dtaOpen(const char *, int);
extern "C" __declspec(dllimport) uint32_t __stdcall dtaRead(uint32_t, void *, uint32_t);
extern "C" __declspec(dllimport) uint32_t __stdcall dtaClose(uint32_t);

static char firstByte(const char *name) {
    auto h = dtaOpen(name, 0);
    if (h == UINT32_MAX) return 0;
    char c = 0;
    auto n = dtaRead(h, &c, 1);
    dtaClose(h);
    return n == 1 ? c : 0;
}
