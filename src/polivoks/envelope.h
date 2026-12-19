// envelope.h - model of the Polivoks envelope generator (identical on the filter board
// У4 and the amplifier board У5).
//
// Circuit: timing capacitor C1 = 5 uF, buffered by A4 (follower), output 0..+6 V.
//   Attack:   a PNP switch (V9) charges C1 from the +12 V side through R9 (200 Ohm) and
//             the "Атака" pot (1 MOhm). Comparator A5 watches the capacitor and ends the
//             attack at the +6 V peak, so the attack is the first half of an RC charge
//             towards +12 V: concave, rather linear, time-to-peak = R C ln 2.
//   Decay:    C1 discharges through R10 (4.3k) + "Затухание" towards the "Пьедестал"
//             (pedestal = sustain) voltage, and stays there while the key is held.
//   Release:  on key-up it discharges through "Послезвучание" towards 0 V.
//   Mode switch (S55 / "Режим генератора огибающей"): trapezoid = the full cycle above;
//   Λ = attack then decay to 0 without holding the pedestal.
//
// A new trigger restarts the attack from wherever the capacitor is (no reset to 0).
// Times given to set() are the knob values: attack = time to peak; decay and release =
// time to settle within 5 % of the target (3 RC).
#pragma once

#include <cmath>

namespace pwx {

class Envelope
{
public:
    enum Stage { Idle, Attack, Decay, Release };

    void prepare(float sampleRate) { fs_ = sampleRate; }
    void reset() { v_ = 0.0f; stage_ = Idle; }

    // Times in ms, pedestal 0..1, ad = Λ mode. Called once per block (uses exp()).
    void set(float attackMs, float decayMs, float pedestal, float releaseMs, bool adMode)
    {
        const float ln2 = 0.69314718f;
        const float tauA = attackMs * 0.001f / ln2;
        const float tauD = decayMs * 0.001f / 3.0f;
        const float tauR = releaseMs * 0.001f / 3.0f;
        ca_ = 1.0f - std::exp(-1.0f / (tauA * fs_));
        cd_ = 1.0f - std::exp(-1.0f / (tauD * fs_));
        cr_ = 1.0f - std::exp(-1.0f / (tauR * fs_));
        ped_ = pedestal;
        ad_ = adMode;
    }

    void gateOn() { stage_ = Attack; }
    void gateOff() { if (stage_ != Idle) stage_ = Release; }

    // One sample (host rate). Output 0..1 (= 0..+6 V).
    float process()
    {
        switch (stage_)
        {
            case Attack:
                v_ += (2.0f - v_) * ca_;                // towards +12 V ...
                if (v_ >= 1.0f) { v_ = 1.0f; stage_ = Decay; }   // ... comparator trips at +6 V
                break;
            case Decay:
                v_ += ((ad_ ? 0.0f : ped_) - v_) * cd_;
                if (ad_ && v_ < 1.0e-4f) { v_ = 0.0f; stage_ = Idle; }
                break;
            case Release:
                v_ -= v_ * cr_;
                if (v_ < 1.0e-5f) { v_ = 0.0f; stage_ = Idle; }
                break;
            case Idle:
            default:
                break;
        }
        return v_;
    }

    float level() const { return v_; }
    bool active() const { return stage_ != Idle; }

private:
    float fs_ = 44100.0f;
    float v_ = 0.0f;
    float ca_ = 0.1f, cd_ = 0.01f, cr_ = 0.01f, ped_ = 0.5f;
    bool ad_ = false;
    Stage stage_ = Idle;
};

} // namespace pwx
