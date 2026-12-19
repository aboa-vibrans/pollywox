// vco.h - model of the Polivoks generator block (У2 / У3), one per oscillator.
//
// What the schematic shows, and what this model keeps of it:
//
//   CV summer A1/A2 (КР140УД8Б) -> exponential converter: matched transistor pair in a
//   К198НТ1А array, reference current held by A3. Modelled as f = f0 * 2^(CV), with the
//   small high-frequency flattening that the finite reset time of the core leaves after
//   the HF trim (R13, 910 Ohm, on "Строй рег.").
//
//   Sawtooth core: the converter's collector current charges C5 (5600 pF); comparator A7
//   fires a transistor reset (V5..V7). The rising ramp is 0..+10 V ("DB" waveform on
//   the sheet). Reset is not instantaneous: its dead time (~1 us here) lengthens every
//   period by a constant amount, so pitch sags slightly at the top of the range.
//
//   Triangle: A9 with diodes V3/V4 is a precision full-wave rectifier of the AC-coupled
//   saw (0..-5 V on the sheet). A rectified saw is a triangle at the same frequency
//   whose corners sit at mid-ramp and at the reset; it stays continuous across the reset.
//
//   Pulse: A10 compares the saw with a reference picked by the "Форма" switch through
//   trimmers (R82..R84): a square and two narrower pulses, ±12 V swing.
//
// Discontinuities (saw reset, comparator edges) are band-limited with PolyBLEP
// residuals evaluated at the oversampled rate.
#pragma once

#include "fastmath.h"

namespace pwx {

class Vco
{
public:
    enum Wave { Triangle = 0, Saw, Square, Pulse, NarrowPulse, kNumWaves };

    void prepare(float sampleRate) { fs_ = sampleRate; }
    void reset(float phase = 0.0f) { phase_ = phase; }

    // Frequency in Hz (already exponential); called at control rate.
    void setFrequency(float hz)
    {
        // Constant reset dead time adds to every period: f_eff = f / (1 + f * t_reset).
        const float f = hz / (1.0f + hz * kResetTime);
        inc_ = clampf(f / fs_, 0.0f, 0.45f);
    }

    void setWave(int w) { wave_ = w; }

    // One sample at the oversampled rate, normalised to roughly +/-1 (the level that
    // reaches the mixer pot through the waveform switch's trimmers).
    float process()
    {
        float t = phase_ + inc_;
        if (t >= 1.0f) t -= 1.0f;
        phase_ = t;
        const float dt = inc_;
        switch (wave_)
        {
            case Triangle:
            {
                // |saw - mid| scaled to +/-1. Continuous; corners at 0 and 0.5.
                const float r = std::fabs(t - 0.5f);
                return 4.0f * r - 1.0f;
            }
            case Saw:
            {
                // Rising ramp, AC coupled. Band-limit the reset step.
                return (2.0f * t - 1.0f) - polyBlep(t, dt);
            }
            case Square:
            case Pulse:
            case NarrowPulse:
            default:
            {
                const float w = wave_ == Square ? 0.5f : (wave_ == Pulse ? kPulseWidth : kNarrowWidth);
                // Comparator: high while the ramp is below the reference.
                float y = t < w ? 1.0f : -1.0f;
                y += polyBlep(t, dt);                          // rising edge at the reset
                float u = t - w;
                if (u < 0.0f) u += 1.0f;
                y -= polyBlep(u, dt);                          // falling edge at the threshold
                // DC of an asymmetric pulse is removed by the output coupling capacitor.
                return y - (2.0f * w - 1.0f);
            }
        }
    }

    float phase() const { return phase_; }

    // Pulse widths of the two narrow "П" positions (from the trimmer network; estimated).
    static constexpr float kPulseWidth = 0.25f;
    static constexpr float kNarrowWidth = 0.10f;
    static constexpr float kResetTime = 1.0e-6f;     // seconds

private:
    static float polyBlep(float t, float dt)
    {
        if (dt <= 0.0f) return 0.0f;
        if (t < dt) { t /= dt; return t + t - t * t - 1.0f; }
        if (t > 1.0f - dt) { t = (t - 1.0f) / dt; return t * t + t + t + 1.0f; }
        return 0.0f;
    }

    float fs_ = 176400.0f;
    float phase_ = 0.0f;
    float inc_ = 0.0f;
    int wave_ = Saw;
};

} // namespace pwx
