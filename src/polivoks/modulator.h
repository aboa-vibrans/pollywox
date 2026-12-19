// modulator.h - model of the Polivoks modulator block (У7).
//
//   Noise: V1 (КТ315Б, reverse-biased junction) -> A1 buffer -> A2 amplifier:
//          white noise for the mixer ("Шум звук.").
//   Control noise: the same noise low-passed by R7/C5 (82k, 0.01 uF, ~190 Hz) and
//          amplified by A3 (x57) to +/-1.5 V ("Шум упр."): a fast random wobble.
//   LFO:   A5 (Schmitt trigger) + A6 (integrator) form a triangle/square oscillator,
//          +/-1.5 V. Rate from the "Частота" pot. The LED (H1) shows the square.
//   Random: V3 (КП303В JFET switch), C6 (0.22 uF) and A4 sample the control noise on
//          each LFO edge (trigger from C8/V4): a stepped random voltage.
//   "Режим" (S58) picks which one goes onto the modulation bus.
//
// Output of process() is the bus voltage normalised to +/-1 (= +/-1.5 V).
#pragma once

#include "fastmath.h"
#include <cmath>

namespace pwx {

class Modulator
{
public:
    enum Shape { Triangle = 0, Square, Random, Noise, kNumShapes };

    void prepare(float sampleRate)
    {
        fs_ = sampleRate;
        // R7 / C5 low-pass of the control noise.
        noiseCoef_ = 1.0f - std::exp(-2.0f * 3.14159265f * 190.0f / fs_);
    }

    void reset()
    {
        tri_ = 0.0f;
        dir_ = 1.0f;
        held_ = 0.0f;
        lpNoise_ = 0.0f;
    }

    void setRate(float hz) { step_ = 4.0f * hz / fs_; }      // triangle spans -1..1 twice per period
    void setShape(int s) { shape_ = s; }

    // Host-rate sample of the modulation bus. 'white' is the shared noise sample.
    float process(float white)
    {
        // Integrator ramps until the Schmitt trigger flips its direction.
        tri_ += dir_ * step_;
        bool edge = false;
        if (tri_ >= 1.0f) { tri_ = 2.0f - tri_; dir_ = -1.0f; edge = true; }
        else if (tri_ <= -1.0f) { tri_ = -2.0f - tri_; dir_ = 1.0f; }

        lpNoise_ += (white - lpNoise_) * noiseCoef_;
        const float ctlNoise = clampf(lpNoise_ * 8.0f, -1.0f, 1.0f);   // A3 gain, clipped at the swing
        if (edge) held_ = ctlNoise;                                      // S&H on the rising square edge

        switch (shape_)
        {
            case Triangle: return tri_;
            case Square:   return dir_ > 0.0f ? -1.0f : 1.0f;   // square is high while the triangle falls
            case Random:   return held_;
            case Noise:
            default:       return ctlNoise;
        }
    }

    float triangle() const { return tri_; }
    bool squareHigh() const { return dir_ < 0.0f; }

private:
    float fs_ = 44100.0f;
    float tri_ = 0.0f, dir_ = 1.0f, step_ = 0.0f;
    float held_ = 0.0f, lpNoise_ = 0.0f, noiseCoef_ = 0.03f;
    int shape_ = Triangle;
};

} // namespace pwx
