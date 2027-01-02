#include "../hf1_pixels.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>

using namespace hf1::pixels;
void require(bool ok) {
    if (!ok) std::abort();
}

// Scalar reference with a full error plane and CRT remainders. Do not copy
// the staggered rows, quotient trick or packing from the fast path.
void compare(Shape s, Team *team = nullptr) {
    const auto stride = s.width + 2;
    const auto pitch = s.width*2 + 19;
    std::vector<unsigned char> in(s.count()*4), out(pitch*s.height, 0xcd);
    std::mt19937 gen(63);
    for (auto &v : in) v = static_cast<unsigned char>(gen());
    Rows work;
    work.resize(workspace(s.width,team != nullptr));
    convert(s, in.data(), out.data(), pitch, work);
    auto serial = out;
    convert(s, in.data(), out.data(), pitch, work, team);
    require(out == serial);
    std::vector<float> err(4*stride*(s.height+1));
    for (unsigned y = 0; y < s.height; ++y) {
        for (unsigned x = 0; x < s.width; ++x) {
            unsigned pixel = 0;
            for (unsigned i = s.format == 23 ? 1 : 0; i != 4; ++i) {
                unsigned bits = s.format == 26 ? 4 : !i ? 1 : s.format == 23 && i == 2 ? 6 : 5;
                const auto k = 4*(y*stride+x+1)+i;
                const float v = in[4*(y*s.width+x)+i] + err[k];
                float d = std::fmod(v, float(1u << (8 - (s.format == 26 ? 5 : bits)))) / 16;
                err[k+4] += d*7;
                err[k+4*stride-4] += d*3;
                err[k+4*stride] += d*5;
                err[k+4*stride+4] += d;
                pixel = (pixel << bits) | (unsigned(std::nearbyint((std::min)(v,255.f))) >> (8-bits));
            }
            uint16_t actual;
            std::memcpy(&actual, out.data()+y*pitch+2*x,2);
            require(actual == pixel);
        }
        for (unsigned x = s.width*2; x < pitch; ++x) require(out[y*pitch+x] == 0xcd);
    }
}

int main() {
    Team team;
    for (unsigned format : {23,24,25,26}) {
        compare({512,512,format,0}, &team);
        compare({1057,260,format,0}, &team);
        for (auto w : {5u,6u,7u,257u,1024u})
            for (auto h : {13u,14u,15u,16u}) compare({w,h,format,0});
        compare({1,4096,format,0});
        compare({4096,1,format,0});
    }
    constexpr uint64_t gib = 1ull << 30;
    require(budget(32*gib,12*gib,0)==6*gib && budget(10*gib,12*gib,0)==2*gib);
    require(budget(32*gib,3*gib,6*gib)==19*gib/4 && !budget(8*gib,2*gib,gib));
    if (std::thread::hardware_concurrency() >= 4) require(team.frontier[3].done.load() != 0);
    Cache c;
    Shape s{256,128,23,0};
    std::vector<unsigned char> src(s.count()*4,7);
    auto bytes = s.count()*6;
    require(!c.reserve(s,src.data(),bytes-1));
    auto p = c.reserve(s,src.data(),bytes);
    require(p && c.size()==bytes);
    p[0]=42;
    require(c.find(s,src.data())[0]==42);
    src[4] ^= 1; // deliberately outside the sample
    require(!c.find(s,src.data()));
    src[4] ^= 1;
    require(!c.find({128,256,23,0},src.data()));
    require(!c.find({256,128,23,0x2000},src.data()));
    require(!c.find({256,128,26,0},src.data()));
    src[0] ^= 1;
    require(c.reserve(s,src.data(),bytes) && c.size()==bytes);
    src[0] ^= 1;
    require(!c.find(s,src.data()));
    require(!c.reserve(s,src.data(),bytes));
    c.nextLoad();
    require(c.reserve(s,src.data(),bytes));
    c.trim(0);
    require(!c.size() && !Shape{8193,8193,23,0}.supported() && !Shape{256,256,21,0}.supported());
    std::puts("pixel conversion, pitch, cache identity and eviction passed");
}
