// Pure temporal-input checks shared by the client and the regression fixture.
#pragma once
#include "dlss_nr.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace dnr {
// A failed allocation can leave a partly rebuilt set. Test every input
// and output the next evaluation will read, even at unchanged dimensions.
template<class Image>
inline bool usableLocal(const Image &image, uint32_t width, uint32_t height) {
    return image.image && image.memory && image.view &&
           image.width == width && image.height == height && width && height;
}

struct SlotCam {
    uint64_t frame = 0;
    uint32_t rw = 0, rh = 0, inGen = 0;
    bool cut = true;
    float view[16], proj[16], prevView[16], prevProj[16];
    float eye[4], up[4], right[4], fwd[4];
};

// Row-major 4x4 (Direct3D's row vectors): a * b, and the inverse (false: none).
inline void Mul4(const float *a, const float *b, float *o) {
    float r[16];
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) r[i * 4 + j] = a[i * 4] * b[j] + a[i * 4 + 1] * b[4 + j] + a[i * 4 + 2] * b[8 + j] + a[i * 4 + 3] * b[12 + j];
    memcpy(o, r, sizeof r);
}
inline bool Inv4(const float *m, float *o) {
    double a[4][8];
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 8; j++) a[i][j] = j < 4 ? m[i * 4 + j] : (j - 4 == i ? 1 : 0);
    for (int c = 0; c < 4; c++) {
        int p = c;
        for (int r = c + 1; r < 4; r++) if (std::fabs(a[r][c]) > std::fabs(a[p][c])) p = r;
        if (!std::isfinite(a[p][c]) || std::fabs(a[p][c]) < 1e-12) return false;
        for (int j = 0; j < 8; j++) std::swap(a[c][j], a[p][j]);
        double d = a[c][c];
        for (int j = 0; j < 8; j++) a[c][j] /= d;
        for (int r = 0; r < 4; r++)
            if (r != c) {
                double f = a[r][c];
                for (int j = 0; j < 8; j++) a[r][j] -= f * a[c][j];
            }
    }
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) o[i * 4 + j] = float(a[i][j + 4]);
    for (int i = 0; i < 16; ++i) if (!std::isfinite(o[i])) return false;
    return true;
}

template<size_t N>
inline bool finiteInputs(const float (&a)[N]) {
    for (float x : a) if (!std::isfinite(x)) return false;
    return true;
}

inline bool validCamera(const FgView &v) {
    return finiteInputs(v.clipToPrevClip) && finiteInputs(v.prevClipToClip) &&
           finiteInputs(v.viewToClip) && finiteInputs(v.clipToView) &&
           finiteInputs(v.camPos) && finiteInputs(v.camUp) &&
           finiteInputs(v.camRight) && finiteInputs(v.camFwd) &&
           std::isfinite(v.camNear) && v.camNear > 0 && std::isfinite(v.camFar) && v.camFar > v.camNear &&
           std::isfinite(v.camFov) && v.camFov > 0 && v.camFov < 3.141593f &&
           std::isfinite(v.camAspect) && v.camAspect > 0;
}

inline bool validFrame(const FgView &v) {
    return v.prepared && v.slot < kSlots && v.count && v.count <= kFgMax &&
           v.renderW && v.renderH && v.outW && v.outH && v.renderW <= v.outW &&
           v.renderH <= v.outH && v.outW <= 16384 && v.outH <= 16384 && validCamera(v);
}

// A reset does not make invalid matrices safe to submit. Reject the
// interpolation only. The original back buffer can still be presented.
inline bool cameraFor(const SlotCam &cam, FgView &v) {
    float iv[16], ip[16], ipv[16], ipp[16], m[16];
    if (!Inv4(cam.view, iv) || !Inv4(cam.proj, ip) ||
        !Inv4(cam.prevView, ipv) || !Inv4(cam.prevProj, ipp)) return false;
    Mul4(ip, iv, m), Mul4(m, cam.prevView, m), Mul4(m, cam.prevProj, v.clipToPrevClip);
    Mul4(ipp, ipv, m), Mul4(m, cam.view, m), Mul4(m, cam.proj, v.prevClipToClip);
    memcpy(v.viewToClip, cam.proj, sizeof v.viewToClip);
    memcpy(v.clipToView, ip, sizeof v.clipToView);
    memcpy(v.camPos, cam.eye, sizeof v.camPos), memcpy(v.camUp, cam.up, sizeof v.camUp);
    memcpy(v.camRight, cam.right, sizeof v.camRight), memcpy(v.camFwd, cam.fwd, sizeof v.camFwd);
    const float *p = cam.proj;   // (_11 _22 _33 _43: 0, 5, 10, 14)
    v.camNear = p[10] != 0 ? -p[14] / p[10] : 0.1f;
    v.camFar = p[10] != 1 ? p[14] / (1 - p[10]) : 10000.f;
    v.camFov = p[5] != 0 ? 2 * std::atan(1 / p[5]) : 1.2f;
    v.camAspect = p[0] != 0 ? p[5] / p[0] : 1.333f;
    return validCamera(v);
}

// An FG request borrows the shown slot's depth and motion. Its D3D11
// writer must wait for the corresponding GPU read even if the CPU gave
// up waiting for the generated pictures. Only an exact ack authorizes
// a GPU wait. Retain the ack across a later texture release request.
struct FrameRead {
    uint64_t backend = 0, frame = 0;
    uint32_t generation = 0;
    bool queued = false;
    bool acknowledge(const FgDone &done) {
        if (!frame || queued) return true;
        if (backend != done.backend || frame != done.frame) return false;
        if (done.signalled) queued = true;
        else *this = {};
        return true;
    }
    template<class Order> bool finish(const FgDone &done, Order order) {
        if (!acknowledge(done)) return false;
        if (queued && !order(generation, frame)) return false;
        *this = {};
        return true;
    }
};
} // namespace dnr
