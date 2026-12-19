// vcf.h - model of the Polivoks filter block (У4).
//
// The circuit (sheet "Блок фильтра (У4)"):
//
//   A1 (КР140УД8Б) + V1 (КТ315Г): the control current summed at A1's inverting input
//   flows through R2 (3k); V1's base-emitter junction sits across R2, so V1's collector
//   current is exponential in the control voltage. That collector current is the bias
//   ("set") current of both К140УД12 op-amps, fed through R5/R8 (110k), which also put
//   a ceiling on it.
//
//   A2, A3: К140УД12 micropower programmable op-amps, used *open loop*. Their gain-
//   bandwidth, slew rate and input-stage tail current all scale with the set current,
//   so each one is effectively a transconductance amplifier driving its own internal
//   compensation capacitor: an OTA-C integrator whose time constant is set by V1.
//
//     input node of A2 (inverting): R4 = 1k to ground, R3 = 47k from A3's output (LP),
//       47k from the mixer, 47k (+ "Резонанс" pot R89) from A2's output (BP):
//       vj = (vin + vLP + k * vBP) / 50
//     input of A3 (non-inverting): R6 = 47k / R7 = 1k from A2's output: vBP / 48
//
//   The 1/48..1/50 dividers keep the signal around a few mV at the bipolar input pairs,
//   whose transfer is tanh(vd / 2Vt). Above ~50 mV differential (about 2.5 V of signal)
//   they saturate and the integrators slew at a rate fixed by the set current: the
//   Polivoks filter's characteristic snarl, which gets much stronger with resonance
//   because the internal levels rise.
//
// Model (voltages in volts, Vs = 50 * 2Vt ~ 2.5 V):
//
//   dvBP/dt = -wc * Vs * tanh((vin + vLP + k vBP) / Vs) - wleak * vBP
//   dvLP/dt =  wc * Vs * tanh(vBP / Vs)                  - wleak * vLP
//   outputs clip at the +/-12.5 V rails (about +/-10.5 V of swing)
//
//   k (damping from the BP feedback through the "Резонанс" pot) falls from ~1.4 towards
//   0 as the pot is turned up. The real op-amps add excess phase: a second pole at
//   M times the small-signal cutoff, set by the same bias currents. By Routh-Hurwitz
//   that subtracts ~1/M from the loop's damping, independent of the cutoff. When the
//   input stages saturate, the large-signal integrator gain a = tanh(u)/u drops while
//   the second pole stays put, so the excess phase, and with it the anti-damping,
//   shrinks in proportion:
//
//       k_net = k - (1/M) * a
//
//   Just past the point where k < 1/M the filter self-oscillates and settles where
//   k = a / M: a nearly clean sine close to the cutoff. Further up the pot it settles
//   deeper in saturation: louder, more triangular, slower. At the very top it runs
//   into the rails.
//
// Discretisation: trapezoidal (TPT) integrators with zero-delay feedback, solved in
// closed form for the linearised system; the tanh terms enter as instantaneous gains
// tanh(u)/u taken at the previous step's operating point (corrected for the new input
// sample). Runs at 2x the host rate.
#pragma once

#include "fastmath.h"

namespace pwx {

class Vcf
{
public:
    void prepare(float sampleRate)
    {
        fs_ = sampleRate;
        leak_ = 1.0f - 2.0f * 3.14159265f * kLeakHz / fs_;
        reset();
    }

    void reset()
    {
        s1_ = s2_ = 0.0f;
        u1_ = u2_ = vinPrev_ = 0.0f;
        bp_ = lp_ = 0.0f;
    }

    // fcHz: integrator unity-gain frequency over the divider (the filter's natural frequency).
    // k: damping from the resonance network.
    void setCoeffs(float fcHz, float k)
    {
        const float pi = 3.14159265f;
        const float nyq = 0.23f * fs_;          // keep the bilinear warp well behaved
        fcHz = clampf(fcHz, 5.0f, nyq);
        g_ = tanSmall(pi * fcHz / fs_);
        k_ = k;
    }

    // One oversampled step; returns the band-pass (A2) or low-pass (A3) output in volts.
    float process(float vin, bool bandpass)
    {
        // Instantaneous gains of the two input stages, taken at the previous step's
        // operating point (the signal at the inputs moves little between steps at 88 kHz).
        const float a1 = tanhRatio((u1_ + vin - vinPrev_) * kInvVs);
        const float a2 = tanhRatio(u2_ * kInvVs);
        vinPrev_ = vin;
        kNet_ = k_ - kExcess * 0.5f * (a1 + a2);
        float vb, vl;
        solve(vin, a1, a2, vb, vl);

        // Rails: the op-amp outputs cannot leave about +/-10.5 V.
        vb = clampf(vb, -kRail, kRail);
        vl = clampf(vl, -kRail, kRail);

        const float x1 = -a1 * (vin + vl + kNet_ * vb);  // integrator inputs (for the state update)
        const float x2 = a2 * vb;
        s1_ = clampf((vb + g_ * x1) * leak_, -kRail, kRail);
        s2_ = clampf((vl + g_ * x2) * leak_, -kRail, kRail);
        u1_ = vin + vl + kNet_ * vb;
        u2_ = vb;
        bp_ = vb;
        lp_ = vl;
        return bandpass ? vb : vl;
    }

    float bandpass() const { return bp_; }
    float lowpass() const { return lp_; }

    static constexpr float kVs = 2.6f;                // 50 * 2Vt: input-stage saturation, in signal volts
    static constexpr float kInvVs = 1.0f / kVs;
    static constexpr float kRail = 10.5f;             // output swing on +/-12.5 V supplies
    static constexpr float kExcess = 0.11f;           // 1/M: op-amp second pole at ~9x the cutoff
    static constexpr float kLeakHz = 0.02f;           // tiny leak standing in for the finite open-loop gain

private:
    // Linear zero-delay solve with fixed nonlinear gains a1 (A2 input stage), a2 (A3 input stage).
    void solve(float vin, float a1, float a2, float& vb, float& vl) const
    {
        const float e = g_ * a2;
        const float ga1 = g_ * a1;
        vb = (s1_ - ga1 * (vin + s2_)) / (1.0f + ga1 * (e + kNet_));
        vl = e * vb + s2_;
    }

    float fs_ = 176400.0f;
    float g_ = 0.0f, k_ = 1.0f, kNet_ = 1.0f, leak_ = 1.0f;
    float s1_ = 0.0f, s2_ = 0.0f;
    float u1_ = 0.0f, u2_ = 0.0f, vinPrev_ = 0.0f;
    float bp_ = 0.0f, lp_ = 0.0f;
};

} // namespace pwx
