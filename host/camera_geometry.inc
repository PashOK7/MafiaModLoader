// Geometry shared by LS3D camera adapters. The matrix block starts 36 bytes after fov_a.
void Mul44(const float *a, const float *b, float *out) {   // out = a * b (row vectors)
    float r[16];
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            r[i * 4 + j] = a[i * 4] * b[j] + a[i * 4 + 1] * b[4 + j] + a[i * 4 + 2] * b[8 + j] + a[i * 4 + 3] * b[12 + j];
    memcpy(out, r, sizeof r);
}
void Cross(const float *a, const float *b, float *o) {
    o[0] = a[1] * b[2] - a[2] * b[1];
    o[1] = a[2] * b[0] - a[0] * b[2];
    o[2] = a[0] * b[1] - a[1] * b[0];
}
bool Normalize(float *v) {
    float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (!(l > 1e-6f) || !std::isfinite(l)) return false;
    v[0] /= l; v[1] /= l; v[2] /= l;
    return true;
}

bool CameraBasis(const MmlViewCamera &c, float (&m)[16], float &fov, float &aspect, std::string *why) {
    if (!std::isfinite(c.world[12]) || !std::isfinite(c.world[13]) || !std::isfinite(c.world[14])) {
        *why = "its eye is not finite";
        return false;
    }
    memcpy(m, c.world, sizeof m);
    float *r = m, *u = m + 4, *f = m + 8;
    if (!Normalize(f)) { *why = "its forward is zero"; return false; }
    Cross(u, f, r);   // right = up x forward (left-handed)
    if (!Normalize(r)) { *why = "its up is along its forward"; return false; }
    Cross(f, r, u);
    m[3] = m[7] = m[11] = 0;
    m[15] = 1;
    float tl = c.tan_left, tr = c.tan_right, td = c.tan_down, tu = c.tan_up;
    if (!(tl + tr > 1e-4f) || !(td + tu > 1e-4f) || !std::isfinite(tl + tr + td + tu)) { *why = "its frustum is empty"; return false; }
    // the symmetric frustum LS3D culls with: it holds the view's
    float tx = std::max(std::max(tl, tr), 1e-3f), ty = std::max(std::max(td, tu), 1e-3f);
    fov = std::min(2.0f * std::atan(tx), 3.1f);
    aspect = std::min(std::max(tx / ty, 0.011f), 99.0f);
    return true;
}

void CameraProjectionSides(uint8_t *block, const MmlViewCamera &c) {
    constexpr int view = 0, projection = 1, combined = 2, back = 4, backProjection = 6, backCombined = 7,
                  nearProjection = 8, nearCombined = 9;
    auto M = [&](int slot) { return reinterpret_cast<float *>(block + 64 * slot); };
    float tl = c.tan_left, tr = c.tan_right, td = c.tan_down, tu = c.tan_up;
    // the sides in each projection, their depth kept: NDC x = _11 x/z + _31 is -1 at -tl and 1 at tr
    for (int slot : {projection, backProjection, nearProjection}) {
        float *p = M(slot);
        p[0] = 2.0f / (tl + tr);
        p[8] = (tl - tr) / (tl + tr);
        p[5] = 2.0f / (td + tu);
        p[9] = (td - tu) / (td + tu);
    }
    Mul44(M(view), M(projection), M(combined));
    Mul44(M(back), M(backProjection), M(backCombined));
    Mul44(M(view), M(nearProjection), M(nearCombined));
}
