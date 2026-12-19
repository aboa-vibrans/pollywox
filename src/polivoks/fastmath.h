// fastmath.h - cheap, allocation-free approximations used in the per-sample circuit models.
//
// The MPC's 32-bit CPUs (Cortex-A17) pay ~50-100 ns for a libm transcendental, and the
// circuit models below run at 4x the host rate, so everything evaluated per sample goes
// through these instead.
#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>

namespace pwx {

inline float clampf(float x, float lo, float hi) { return x < lo ? lo : (x > hi ? hi : x); }

inline int floorToInt(float x)
{
    int i = (int)x;
    return (x < (float)i) ? i - 1 : i;
}

// 2^x, relative error < 2e-7 over the whole range used here.
inline float exp2Fast(float x)
{
    x = clampf(x, -120.0f, 120.0f);
    const int i = floorToInt(x);
    const float f = x - (float)i;
    const float p = 1.0f + f * (0.69314718f + f * (0.24022651f + f * (0.05550411f + f * (0.00961813f + f * 0.00133336f))));
    const int32_t bits = (int32_t)(i + 127) << 23;
    float s;
    std::memcpy(&s, &bits, sizeof(s));
    return p * s;
}

// tanh by a 7/6 Pade approximant: |error| < 2e-5 up to |x| = 4.97, where it meets 1.
inline float tanhFast(float x)
{
    if (x > 4.97f) return 1.0f;
    if (x < -4.97f) return -1.0f;
    const float x2 = x * x;
    const float n = x * (135135.0f + x2 * (17325.0f + x2 * (378.0f + x2)));
    const float d = 135135.0f + x2 * (62370.0f + x2 * (3150.0f + 28.0f * x2));
    return n / d;
}

// tanh(x) / x (the large-signal "gain" of a differential pair), 1 at x = 0.
inline float tanhRatio(float x)
{
    const float ax = std::fabs(x);
    if (ax > 4.97f) return 1.0f / ax;
    const float x2 = x * x;
    const float n = 135135.0f + x2 * (17325.0f + x2 * (378.0f + x2));
    const float d = 135135.0f + x2 * (62370.0f + x2 * (3150.0f + 28.0f * x2));
    return n / d;
}

// tan(x) for 0 <= x <= ~0.75 (bilinear pre-warping of cutoffs well below Nyquist).
inline float tanSmall(float x)
{
    const float x2 = x * x;
    return x * (1.0f + x2 * (0.33333333f + x2 * (0.13333333f + x2 * (0.05396825f + x2 * (0.02186949f + x2 * 0.00886324f)))));
}

// Tiny deterministic noise source (xorshift32), uniform in [-1, 1).
struct Rng
{
    uint32_t s = 0x12345678u;
    explicit Rng(uint32_t seed = 0x12345678u) : s(seed ? seed : 0x12345678u) {}
    uint32_t next() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
    float bipolar() { return (float)(next() >> 8) * (2.0f / 16777216.0f) - 1.0f; }
    float unipolar() { return (float)(next() >> 8) * (1.0f / 16777216.0f); }
};

} // namespace pwx
