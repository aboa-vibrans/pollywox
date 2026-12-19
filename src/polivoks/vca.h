// vca.h - model of the Polivoks amplifier block (У5).
//
// Two cascaded К118УД1 stages. Each is a long-tailed transistor pair: the signal comes
// in through a 20k / 200 Ohm divider (1/100), the tail current sets the gain, and a
// КР140УД8Б (A2, A4) turns the differential collector signal into a single-ended one:
//
//   stage 1 (A1/A2): tail current = bias + "Модуляция" (the modulator bus): tremolo
//   stage 2 (A3/A4): tail current from the amplifier envelope
//
// A differential pair passes I_tail * tanh(vd / 2Vt). With the 1/100 divider the
// knee is ~5 V of signal: clean at normal levels, but it rounds off the big
// resonant peaks the filter can make.
#pragma once

#include "fastmath.h"

namespace pwx {

struct Vca
{
    static constexpr float kVs = 5.2f;                // 100 * 2Vt
    static constexpr float kInvVs = 1.0f / kVs;

    // in: filter output (V); tail1: 0..2 (1 = no tremolo); tail2: envelope 0..1.
    static float process(float in, float tail1, float tail2)
    {
        const float s1 = kVs * tanhFast(in * kInvVs) * tail1;        // gain ~1 at tail1 = 1
        return kVs * tanhFast(s1 * kInvVs) * tail2;
    }
};

} // namespace pwx
