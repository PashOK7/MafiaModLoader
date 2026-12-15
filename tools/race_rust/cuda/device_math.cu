#include <math.h>

#if defined(RR_WIDE_FLOAT_MATH)
extern "C" __device__ float rr_atan2f(float y, float x) { return float(atan2(double(y), double(x))); }
extern "C" __device__ float rr_atanf(float x) { return float(atan(double(x))); }
extern "C" __device__ float rr_tanf(float x) { return float(tan(double(x))); }
#else
extern "C" __device__ float rr_atan2f(float y, float x) { return atan2f(y, x); }
extern "C" __device__ float rr_atanf(float x) { return atanf(x); }
extern "C" __device__ float rr_tanf(float x) { return tanf(x); }
#endif
extern "C" __device__ double rr_acos(double x) { return acos(x); }
extern "C" __device__ double rr_tan(double x) { return tan(x); }
extern "C" __device__ double rr_sin(double x) { return sin(x); }
extern "C" __device__ double rr_cos(double x) { return cos(x); }
