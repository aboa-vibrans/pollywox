// Pollywox - an MPC / Force instrument plugin by Aboa Vibrans
//
// A circuit-derived recreation of the Polivoks, the duophonic analogue synthesizer made
// in the USSR in the 1980s. Each block of the original's schematic (blocks У1..У7) has
// its own model in src/polivoks/; the header comment of each file explains the circuit
// and what the model keeps of it. See README.md for the analysis.
//
// Signal flow (as on the original):
//
//   keyboard (У1): 1 voice / glissando / 2 voices (generator I = lowest key,
//                  generator II = highest key); single gate, re-trigger on every key
//        |
//   generator I (У2) --+
//   generator II (У3) -+--> mixer (У6) --> filter (У4) --> amplifier (У5) --> output (У6)
//   noise (У7) --------+                   ^ cutoff:      ^ tail 1: modulation
//                                          |  envelope,   | tail 2: envelope
//   modulator (У7): triangle / square /    |  modulation, |
//   random / noise -> modulation bus ------+--------------+--> generators' pitch
//
//   The generators, mixer and filter run at 2x the host rate (88.2 kHz) and a
//   polyphase IIR half-band filter brings the result back to 44.1 kHz. The amplifier,
//   envelopes, modulator, pitch and cutoff control voltages run at the host rate.
//
// Rules from the SDK honoured here: no allocation/locks/I/O in process(); parameter 0
// (Volume) is harmless when the host nudges it; ids and order never change (append only).

#include "mpc_plugin.h"

#include "dsp/math.h"
#include "polivoks/decimator.h"
#include "polivoks/envelope.h"
#include "polivoks/fastmath.h"
#include "polivoks/modulator.h"
#include "polivoks/vca.h"
#include "polivoks/vcf.h"
#include "polivoks/vco.h"

#include <cmath>
#include <string>

namespace {

// Parameter indices. ORDER IS PERMANENT: append new ones at the end only.
enum ParamIndex
{
    kVolume = 0,   // dB, "Громкость". Param 0: the MPC nudges it on load, keep harmless.

    // Generator I ("Генератор I")
    kRange1,       // register 32' .. 2'
    kWave1,        // waveform: triangle, saw, square, pulse, narrow pulse
    kMod1,         // %, modulation bus -> pitch
    kTune,         // cents, master tuning ("Строй")

    // Generator II ("Генератор II")
    kRange2,
    kWave2,
    kMod2,
    kDetune,       // -1..1, "Расстройка": +/-7 semitones with a fine centre

    // Mixer ("Микшер")
    kMix1,         // %, generator I level
    kMix2,         // %, generator II level
    kMixNoise,     // %, noise level

    // Modulator ("Модулятор")
    kModRate,      // Hz
    kModShape,     // triangle, square, random (sample & hold), noise
    kWheelMod,     // %, mod wheel -> vibrato from the modulator (MPC addition)
    kPressMod,     // %, channel pressure -> vibrato (MPC addition)

    // Filter ("Фильтр")
    kCutoff,       // Hz, "Частота среза"
    kResonance,    // %, "Резонанс"
    kFiltMod,      // %, modulation bus -> cutoff
    kFiltEnv,      // %, filter envelope -> cutoff ("Огибающая")

    // Filter envelope
    kFAttack, kFDecay, kFPedestal, kFRelease,
    // Amplifier envelope
    kAAttack, kADecay, kAPedestal, kARelease,

    // Amplifier and modes
    kAmpMod,       // %, modulation bus -> amplifier (tremolo)
    kFiltMode,     // LP / BP ("ФНЧ" / "ППФ")
    kFEnvMode,     // ADSR (trapezoid) / AD (Λ)
    kAEnvMode,

    // Keyboard and performance
    kKeys,         // 1 Voice / Gliss / 2 Voice
    kGlide,        // ms, "Глиссандо" (active in Gliss mode, as on the original)
    kBendRange,    // semitones (MPC addition)
    kKbdTrack,     // %, keyboard -> cutoff
    kVelAmp,       // %, velocity -> amplifier (MPC addition)
    kVelFilter,    // %, velocity -> filter envelope (MPC addition)
    kPriority,     // Low / Last: which key 1-voice mode follows (original: low)
    kDrift,        // %, analogue pitch drift

    kNumParams
};

constexpr int kOS = 2;                        // oversampling factor
constexpr int kCtl = 4;                       // control-rate divider

const std::vector<std::string> kRanges = {"32'", "16'", "8'", "4'", "2'"};
const std::vector<std::string> kWaves = {"Triangle", "Saw", "Square", "Pulse", "Narrow"};

// Simple one-pole parameter smoother.
struct Slew
{
    float v = 0.0f, c = 1.0f;
    void setTime(float ms, float fs) { c = 1.0f - std::exp(-1.0f / (ms * 0.001f * fs)); }
    float step(float target) { v += (target - v) * c; return v; }
};

} // namespace

class Pollywox : public mpc::Plugin
{
public:
    Pollywox() : mpc::Plugin(makeInfo())
    {
        using namespace mpc;
        addParam(floatParam ("volume",    "Volume",      -40.0f, 6.0f, -6.0f, "dB", 1));

        addParam(choiceParam("range1",    "Gen1 Range",  kRanges, 1));
        addParam(choiceParam("wave1",     "Gen1 Wave",   kWaves, 1));
        addParam(floatParam ("mod1",      "Gen1 Mod",    0.0f, 100.0f, 0.0f, "%", 0));
        addParam(floatParam ("tune",      "Tune",        -100.0f, 100.0f, 0.0f, "ct", 0));

        addParam(choiceParam("range2",    "Gen2 Range",  kRanges, 1));
        addParam(choiceParam("wave2",     "Gen2 Wave",   kWaves, 2));
        addParam(floatParam ("mod2",      "Gen2 Mod",    0.0f, 100.0f, 0.0f, "%", 0));
        addParam(floatParam ("detune",    "Gen2 Detune", -1.0f, 1.0f, 0.0f, "", 2));

        addParam(floatParam ("mix1",      "Mix Gen1",    0.0f, 100.0f, 80.0f, "%", 0));
        addParam(floatParam ("mix2",      "Mix Gen2",    0.0f, 100.0f, 0.0f, "%", 0));
        addParam(floatParam ("mixnoise",  "Mix Noise",   0.0f, 100.0f, 0.0f, "%", 0));

        addParam(logParam   ("modrate",   "Mod Rate",    0.1f, 40.0f, 4.0f, "Hz", 2));
        addParam(choiceParam("modshape",  "Mod Shape",   {"Triangle", "Square", "Random", "Noise"}, 0));
        addParam(floatParam ("wheelmod",  "Wheel Mod",   0.0f, 100.0f, 30.0f, "%", 0));
        addParam(floatParam ("pressmod",  "Press Mod",   0.0f, 100.0f, 0.0f, "%", 0));

        addParam(logParam   ("cutoff",    "Cutoff",      30.0f, 16000.0f, 900.0f, "Hz", 0));
        addParam(floatParam ("reso",      "Resonance",   0.0f, 100.0f, 25.0f, "%", 0));
        addParam(floatParam ("filtmod",   "Filter Mod",  0.0f, 100.0f, 0.0f, "%", 0));
        addParam(floatParam ("filtenv",   "Filter Env",  0.0f, 100.0f, 50.0f, "%", 0));

        addParam(logParam   ("fatt",      "F Attack",    1.0f, 3500.0f, 2.0f, "ms", 0));
        addParam(logParam   ("fdec",      "F Decay",     10.0f, 15000.0f, 600.0f, "ms", 0));
        addParam(floatParam ("fped",      "F Pedestal",  0.0f, 100.0f, 30.0f, "%", 0));
        addParam(logParam   ("frel",      "F Release",   10.0f, 15000.0f, 400.0f, "ms", 0));

        addParam(logParam   ("aatt",      "A Attack",    1.0f, 3500.0f, 2.0f, "ms", 0));
        addParam(logParam   ("adec",      "A Decay",     10.0f, 15000.0f, 800.0f, "ms", 0));
        addParam(floatParam ("aped",      "A Pedestal",  0.0f, 100.0f, 80.0f, "%", 0));
        addParam(logParam   ("arel",      "A Release",   10.0f, 15000.0f, 300.0f, "ms", 0));

        addParam(floatParam ("ampmod",    "Amp Mod",     0.0f, 100.0f, 0.0f, "%", 0));
        addParam(choiceParam("filtmode",  "Filter Mode", {"LP", "BP"}, 0));
        addParam(choiceParam("fenvmode",  "F Env Mode",  {"ADSR", "AD"}, 0));
        addParam(choiceParam("aenvmode",  "A Env Mode",  {"ADSR", "AD"}, 0));

        addParam(choiceParam("keys",      "Keys",        {"1 Voice", "Gliss", "2 Voice"}, 0));
        addParam(logParam   ("glide",     "Glide",       5.0f, 3000.0f, 120.0f, "ms", 0));
        addParam(intParam   ("bend",      "Bend Range",  0, 12, 2, "st"));
        addParam(floatParam ("kbdtrack",  "Kbd Track",   0.0f, 100.0f, 50.0f, "%", 0));
        addParam(floatParam ("velamp",    "Vel > Amp",   0.0f, 100.0f, 0.0f, "%", 0));
        addParam(floatParam ("velfilt",   "Vel > Filter",0.0f, 100.0f, 0.0f, "%", 0));
        addParam(choiceParam("priority",  "Note Prio",   {"Low", "Last"}, 0));
        addParam(floatParam ("drift",     "Drift",       0.0f, 100.0f, 25.0f, "%", 0));

        addPrograms();
    }

    void prepare(double sampleRate, int) override
    {
        fs_ = (float)sampleRate;
        fsOs_ = fs_ * (float)kOS;
        vco1_.prepare(fsOs_);
        vco2_.prepare(fsOs_);
        vcf_.prepare(fsOs_);
        envF_.prepare(fs_);
        envA_.prepare(fs_);
        mod_.prepare(fs_);
        dec_.design(0.05);
        for (Slew* s : {&mix1_, &mix2_, &mixN_, &gain_, &ampMod_})
            s->setTime(8.0f, fs_);
        const float fsCtl = fs_ / (float)kCtl;
        cutoffOct_.setTime(8.0f, fsCtl);
        k_.setTime(8.0f, fsCtl);
        wheel_.setTime(20.0f, fsCtl);
        press_.setTime(30.0f, fsCtl);
        // Input coupling of the filter (0.22 uF into ~48k): ~15 Hz high-pass, at the oversampled rate.
        hpCoef_ = std::exp(-2.0f * 3.14159265f * 15.0f / fsOs_);
        // Output coupling capacitors (C3 50 uF etc.): ~5 Hz.
        dcCoef_ = std::exp(-2.0f * 3.14159265f * 5.0f / fs_);
        driftCoef_ = 1.0f - std::exp(-2.0f * 3.14159265f * 0.25f * (float)kCtl / fs_);
        reset();
    }

    void reset() override
    {
        vco1_.reset(0.0f);
        vco2_.reset(0.37f);
        vcf_.reset();
        envF_.reset();
        envA_.reset();
        mod_.reset();
        dec_.reset();
        numHeld_ = 0;
        for (bool& d : down_) d = false;
        for (bool& s : sustained_) s = false;
        sustain_ = false;
        cv1_ = cv2_ = target1_ = target2_ = 48.0f;
        bend_ = 0.0f;
        wheel_.v = press_.v = 0.0f;
        hpX_ = hpY_ = dcX_ = dcY_ = 0.0f;
        drift1_ = drift2_ = 0.0f;
        ctlCount_ = 0;
        cutoffOct_.v = std::log2(get(kCutoff));
        k_.v = dampingFor(get(kResonance));
        mix1_.v = level(get(kMix1));
        mix2_.v = level(get(kMix2));
        mixN_.v = level(get(kMixNoise));
        gain_.v = mpc::dsp::dbToGain(get(kVolume));
        ampMod_.v = get(kAmpMod) * 0.01f;
    }

    bool formatValue(int index, float plain, std::string& out) override
    {
        char buf[32];
        if (index == kDetune)
        {
            const float st = detuneSemitones(plain);
            if (std::fabs(st) < 1.0f) std::snprintf(buf, sizeof(buf), "%+.0f ct", st * 100.0f);
            else std::snprintf(buf, sizeof(buf), "%+.2f st", st);
            out = buf;
            return true;
        }
        return false;
    }

    void process(mpc::ProcessContext& ctx) override
    {
        float* outL = ctx.outputs[0];
        float* outR = ctx.numOutputs > 1 ? ctx.outputs[1] : nullptr;
        const int n = ctx.numFrames;

        readBlockSettings();

        int ev = 0;
        for (int i = 0; i < n; ++i)
        {
            while (ev < ctx.numMidiEvents && ctx.midi[ev].sampleOffset <= i) handleMidi(ctx.midi[ev++]);
            const float y = renderSample();
            outL[i] = y;
            if (outR) outR[i] = y;
        }
        while (ev < ctx.numMidiEvents) handleMidi(ctx.midi[ev++]);
    }

private:
    static mpc::PluginInfo makeInfo()
    {
        mpc::PluginInfo info;
        info.name         = "Pollywox";
        info.vendor       = "Aboa Vibrans";     // must match plugin.json "manufacturer"
        info.uniqueId     = MPC_FOURCC('A', 'v', 'P', 'w');   // must match plugin.json "uid"
        info.version      = 1000;
        info.isInstrument = true;
        info.numInputs    = 0;
        info.numOutputs   = 2;
        return info;
    }

    // ---- parameter laws ---------------------------------------------------

    static float detuneSemitones(float x) { return 7.0f * x * x * x; }       // fine around the centre
    static float level(float pct) { const float p = pct * 0.01f; return p * p; }   // audio-taper pot
    // Resonance pot -> damping k of the BP feedback into A2's input node. The filter
    // subtracts the op-amps' excess phase (~0.11) from it; the difference crosses zero
    // at 93 % of the pot, where self-oscillation starts. Q ~ 0.7 at 0 %, ~2.5 at 50 %,
    // ~8 at 80 %.
    static float dampingFor(float pct)
    {
        const float r = pwx::clampf(pct * 0.01f, 0.0f, 1.0f);
        constexpr float r0 = 0.93f, kx = pwx::Vcf::kExcess;
        if (r < r0) return kx + (1.4f - kx) * std::pow(1.0f - r / r0, 1.2f);
        return kx * (1.0f - 0.6f * (r - r0) / (1.0f - r0));
    }

    void readBlockSettings()
    {
        bs_.range1 = (float)(getInt(kRange1) - 2) * 12.0f;
        bs_.range2 = (float)(getInt(kRange2) - 2) * 12.0f;
        vco1_.setWave(getInt(kWave1));
        vco2_.setWave(getInt(kWave2));
        bs_.mod1 = modDepthSemis(get(kMod1));
        bs_.mod2 = modDepthSemis(get(kMod2));
        bs_.tune = get(kTune) * 0.01f;
        bs_.detune = detuneSemitones(get(kDetune));
        bs_.mix1 = level(get(kMix1));
        bs_.mix2 = level(get(kMix2));
        bs_.mixN = level(get(kMixNoise));
        mod_.setRate(get(kModRate));
        mod_.setShape(getInt(kModShape));
        bs_.wheelMod = get(kWheelMod) * 0.01f;
        bs_.pressMod = get(kPressMod) * 0.01f;
        bs_.cutoffOct = std::log2(get(kCutoff));
        bs_.k = dampingFor(get(kResonance));
        const float fm = get(kFiltMod) * 0.01f;
        bs_.filtMod = 4.0f * fm * fm;                 // octaves at full modulation bus
        bs_.filtEnv = 8.0f * get(kFiltEnv) * 0.01f;   // octaves at the envelope peak
        envF_.set(get(kFAttack), get(kFDecay), get(kFPedestal) * 0.01f, get(kFRelease), getInt(kFEnvMode) == 1);
        envA_.set(get(kAAttack), get(kADecay), get(kAPedestal) * 0.01f, get(kARelease), getInt(kAEnvMode) == 1);
        bs_.ampMod = get(kAmpMod) * 0.01f;
        bs_.bandpass = getInt(kFiltMode) == 1;
        bs_.keys = getInt(kKeys);
        bs_.glideCoef = 1.0f - std::exp(-(float)kCtl / (get(kGlide) * 0.001f / 3.0f * fs_));
        bs_.bendRange = (float)getInt(kBendRange);
        bs_.kbdTrack = get(kKbdTrack) * 0.01f;
        bs_.velAmp = get(kVelAmp) * 0.01f;
        bs_.velFilt = get(kVelFilter) * 0.01f;
        bs_.lowPriority = getInt(kPriority) == 0;
        bs_.drift = get(kDrift) * 0.01f;
        bs_.gain = mpc::dsp::dbToGain(get(kVolume));
    }

    static float modDepthSemis(float pct) { const float m = pct * 0.01f; return 12.0f * m * m; }

    // Control voltages: keyboard CV + glissando, pitch of both generators, filter cutoff.
    void updateControl(float modBus, float eF)
    {
        // Keyboard CV with the glissando RC (only in Gliss mode).
        if (bs_.keys == 1) { cv1_ += (target1_ - cv1_) * bs_.glideCoef; cv2_ += (target2_ - cv2_) * bs_.glideCoef; }
        else { cv1_ = target1_; cv2_ = target2_; }

        // Slow analogue drift of each generator (filtered noise).
        drift1_ += (rngDrift_.bipolar() * 3.0f - drift1_) * driftCoef_;
        drift2_ += (rngDrift_.bipolar() * 3.0f - drift2_) * driftCoef_;
        const float driftSemis = bs_.drift * 0.12f;    // up to ~ +/-12 cents of wander

        const float w = wheel_.step(wheelTarget_);
        const float pr = press_.step(pressTarget_);
        const float vib = modBus * (w * bs_.wheelMod + pr * bs_.pressMod);   // up to +/-1 semitone each
        const float common = bs_.tune + bend_ * bs_.bendRange + vib;

        const float p1 = cv1_ + bs_.range1 + common + modBus * bs_.mod1 + drift1_ * driftSemis + noteOffset1_ * bs_.drift;
        const float p2 = cv2_ + bs_.range2 + common + bs_.detune + modBus * bs_.mod2 + drift2_ * driftSemis + noteOffset2_ * bs_.drift;
        vco1_.setFrequency(440.0f * pwx::exp2Fast((p1 - 69.0f) * (1.0f / 12.0f)));
        vco2_.setFrequency(440.0f * pwx::exp2Fast((p2 - 69.0f) * (1.0f / 12.0f)));

        // Filter control: exponential converter (A1/V1) with the set-current ceiling of R5/R8.
        const float velF = 1.0f - bs_.velFilt + bs_.velFilt * velocity_;
        const float oct = cutoffOct_.step(bs_.cutoffOct) + eF * bs_.filtEnv * velF + modBus * bs_.filtMod
                        + bs_.kbdTrack * (cv1_ - 60.0f) * (1.0f / 12.0f);
        const float fc = pwx::exp2Fast(oct);
        const float fcLimited = fc / std::sqrt(1.0f + fc * fc * (1.0f / (kFcMax * kFcMax)));
        vcf_.setCoeffs(fcLimited, k_.step(bs_.k));
    }

    // ---- one host-rate sample ------------------------------------------------

    float renderSample()
    {
        const float white = rng_.bipolar();
        const float modBus = mod_.process(white);
        const float eF = envF_.process();
        const float eA = envA_.process();

        // Pitch and cutoff control voltages are recomputed every kCtl samples (~11 kHz).
        if (--ctlCount_ <= 0)
        {
            ctlCount_ = kCtl;
            updateControl(modBus, eF);
        }

        const float m1 = mix1_.step(bs_.mix1), m2 = mix2_.step(bs_.mix2), mn = mixN_.step(bs_.mixN);
        const float am = ampMod_.step(bs_.ampMod);
        const float tail1 = 1.0f + am * modBus;
        const float velA = 1.0f - bs_.velAmp + bs_.velAmp * velocity_;
        const float tail2 = eA * velA;

        float os[kOS];
        for (int k = 0; k < kOS; ++k)
        {
            const float noise = rng_.bipolar() * 1.2f;
            float mixed = mn * noise;
            // A generator whose mixer pot is at zero is not heard; skip its model (it stays free-running
            // in pitch, its phase simply restarts where it was when it is turned up again).
            if (m1 > 1.0e-6f) mixed += m1 * vco1_.process();
            if (m2 > 1.0e-6f) mixed += m2 * vco2_.process();
            // Input coupling capacitor of the filter.
            const float x = hpCoef_ * (hpY_ + mixed - hpX_);
            hpX_ = mixed;
            hpY_ = x;
            // The circuit's own noise (~0.1 mV at the input) is what starts self-oscillation.
            os[k] = vcf_.process(x + noise * 1.0e-4f, bs_.bandpass);
        }
        float out = pwx::Vca::process(dec_.process(os[0], os[1]), tail1, tail2);

        // Output stage coupling capacitor, volume, and the line driver's swing.
        const float dc = out - dcX_ + dcCoef_ * dcY_;
        dcX_ = out;
        dcY_ = dc;
        const float g = gain_.step(bs_.gain);
        return outputLimit(dc * kOutScale * g);
    }

    // The line driver (A4 + V3/V4 on the mixer board) runs out of swing softly; below
    // 0.9 of full scale the output stays linear.
    static float outputLimit(float x)
    {
        const float ax = std::fabs(x);
        if (ax <= 0.9f) return x;
        const float y = 0.9f + 0.1f * pwx::tanhFast((ax - 0.9f) * 10.0f);
        return x < 0.0f ? -y : y;
    }

    // ---- keyboard (У1) --------------------------------------------------------

    void handleMidi(const mpc::MidiEvent& e)
    {
        if (e.isNoteOn())
        {
            const int note = e.note();
            if (!down_[note] && !sustained_[note]) addHeld(note);
            down_[note] = true;
            sustained_[note] = false;
            velocity_ = (float)e.velocity() / 127.0f;
            updatePitches();
            // Every key press sends a trigger pulse ("Вх. имп. зап."): both envelopes restart their attack.
            envF_.gateOn();
            envA_.gateOn();
        }
        else if (e.isNoteOff())
        {
            const int note = e.note();
            if (!down_[note]) return;
            down_[note] = false;
            if (sustain_) { sustained_[note] = true; return; }
            removeHeld(note);
            afterRelease();
        }
        else if (e.isController())
        {
            if (e.isAllNotesOff()) { allOff(); return; }
            if (e.controller() == 1) wheelTarget_ = (float)e.controllerValue() / 127.0f;
            else if (e.controller() == 64)
            {
                sustain_ = e.controllerValue() >= 64;
                if (!sustain_)
                {
                    bool changed = false;
                    for (int nn = 0; nn < 128; ++nn)
                        if (sustained_[nn]) { sustained_[nn] = false; removeHeld(nn); changed = true; }
                    if (changed) afterRelease();
                }
            }
        }
        else if (e.isPitchBend())
        {
            bend_ = (float)e.pitchBend() / 8192.0f;
        }
        else if (e.isAftertouch())
        {
            pressTarget_ = (float)e.data[1] / 127.0f;
        }
    }

    void afterRelease()
    {
        if (numHeld_ == 0)
        {
            envF_.gateOff();
            envA_.gateOff();          // the keyboard CV stays where it was (sample & hold)
        }
        else updatePitches();
    }

    void addHeld(int note)
    {
        if (numHeld_ < kMaxHeld) held_[numHeld_++] = note;
        else { for (int i = 1; i < kMaxHeld; ++i) held_[i - 1] = held_[i]; held_[kMaxHeld - 1] = note; }
    }

    void removeHeld(int note)
    {
        int w = 0;
        for (int i = 0; i < numHeld_; ++i) if (held_[i] != note) held_[w++] = held_[i];
        numHeld_ = w;
    }

    void updatePitches()
    {
        if (numHeld_ == 0) return;
        int lo = held_[0], hi = held_[0];
        for (int i = 1; i < numHeld_; ++i) { if (held_[i] < lo) lo = held_[i]; if (held_[i] > hi) hi = held_[i]; }
        const int last = held_[numHeld_ - 1];
        float n1, n2;
        if (bs_.keys == 2) { n1 = (float)lo; n2 = (float)hi; }
        else { n1 = n2 = (float)(bs_.lowPriority ? lo : last); }
        if (n1 != target1_) noteOffset1_ = rngDrift_.bipolar() * 0.03f;
        if (n2 != target2_) noteOffset2_ = rngDrift_.bipolar() * 0.03f;
        // In glissando mode even the first key of a phrase slides from the last pitch:
        // the original keyboard holds its CV after the keys are released.
        target1_ = n1;
        target2_ = n2;
    }

    void allOff()
    {
        numHeld_ = 0;
        for (bool& d : down_) d = false;
        for (bool& s : sustained_) s = false;
        envF_.gateOff();
        envA_.gateOff();
    }

    // ---- presets ---------------------------------------------------------------

    void addPrograms()
    {
        struct V { int i; float v; };
        auto prog = [this](const char* name, std::initializer_list<V> over) {
            std::vector<float> vals((size_t)kNumParams);
            for (int i = 0; i < kNumParams; ++i) vals[(size_t)i] = param(i).def;
            for (const V& o : over) vals[(size_t)o.i] = o.v;
            addProgram(name, vals);
        };
        prog("Init", {});
        prog("Polivoks Bass", {{kRange1, 0}, {kWave1, 1}, {kRange2, 1}, {kWave2, 2}, {kMix1, 85}, {kMix2, 75},
                               {kCutoff, 180}, {kResonance, 70}, {kFiltEnv, 62}, {kFAttack, 1}, {kFDecay, 260},
                               {kFPedestal, 0}, {kFRelease, 120}, {kAAttack, 1}, {kADecay, 500}, {kAPedestal, 70},
                               {kARelease, 90}, {kKbdTrack, 60}});
        prog("Scream Lead", {{kWave1, 1}, {kWave2, 1}, {kRange2, 1}, {kDetune, 0.12f}, {kMix1, 90}, {kMix2, 90},
                             {kCutoff, 700}, {kResonance, 88}, {kFiltEnv, 45}, {kFDecay, 1200}, {kFPedestal, 40},
                             {kKeys, 1}, {kGlide, 90}, {kMod1, 18}, {kMod2, 18}, {kModRate, 5.5f}, {kWheelMod, 60}});
        prog("Duo Fifths", {{kKeys, 2}, {kWave1, 3}, {kWave2, 2}, {kRange1, 2}, {kRange2, 2}, {kMix1, 80}, {kMix2, 80},
                            {kCutoff, 1400}, {kResonance, 40}, {kFiltEnv, 30}, {kAAttack, 15}, {kARelease, 600}});
        prog("Siren", {{kWave1, 0}, {kRange1, 3}, {kMod1, 85}, {kModRate, 0.6f}, {kModShape, 0}, {kCutoff, 4000},
                       {kResonance, 30}, {kFiltEnv, 0}, {kAPedestal, 100}, {kARelease, 1500}});
        prog("Random Bleeps", {{kWave1, 3}, {kRange1, 2}, {kModShape, 2}, {kModRate, 7.0f}, {kFiltMod, 80},
                               {kCutoff, 900}, {kResonance, 82}, {kFiltMode, 1}, {kFiltEnv, 20}, {kAPedestal, 100}});
        prog("Wind", {{kMix1, 0}, {kMixNoise, 90}, {kFiltMode, 1}, {kCutoff, 800}, {kResonance, 86}, {kFiltMod, 55},
                      {kModRate, 0.25f}, {kFiltEnv, 0}, {kAAttack, 900}, {kAPedestal, 100}, {kARelease, 4000}});
        prog("Self Oscillation", {{kMix1, 0}, {kResonance, 95}, {kCutoff, 440}, {kKbdTrack, 100}, {kFiltEnv, 0},
                                  {kAPedestal, 100}, {kARelease, 200}});
    }

    // ---- state -------------------------------------------------------------------

    static constexpr int kMaxHeld = 16;
    static constexpr float kFcMax = 30000.0f;    // ceiling from R5/R8 limiting the set current
    static constexpr float kOutScale = 0.5f;      // volts at the amplifier -> host full scale (2 V = 0 dBFS)

    struct BlockSettings
    {
        float range1 = 0, range2 = 0, mod1 = 0, mod2 = 0, tune = 0, detune = 0;
        float mix1 = 0, mix2 = 0, mixN = 0, wheelMod = 0, pressMod = 0;
        float cutoffOct = 10, k = 1, filtMod = 0, filtEnv = 0, ampMod = 0;
        bool bandpass = false, lowPriority = true;
        int keys = 0;
        float glideCoef = 1, bendRange = 2, kbdTrack = 0.5f, velAmp = 0, velFilt = 0, drift = 0, gain = 1;
    } bs_;

    pwx::Vco vco1_, vco2_;
    pwx::Vcf vcf_;
    pwx::Envelope envF_, envA_;
    pwx::Modulator mod_;
    pwx::HalfbandDecimator<10> dec_;
    pwx::Rng rng_{0x2468ACE1u}, rngDrift_{0x13579BDFu};

    Slew cutoffOct_, k_, mix1_, mix2_, mixN_, gain_, ampMod_, wheel_, press_;
    float fs_ = 44100.0f, fsOs_ = 176400.0f;
    float hpCoef_ = 1.0f, hpX_ = 0.0f, hpY_ = 0.0f;
    float dcCoef_ = 1.0f, dcX_ = 0.0f, dcY_ = 0.0f;
    float driftCoef_ = 0.0f, drift1_ = 0.0f, drift2_ = 0.0f, noteOffset1_ = 0.0f, noteOffset2_ = 0.0f;

    int ctlCount_ = 0;
    int held_[kMaxHeld] = {};
    int numHeld_ = 0;
    bool down_[128] = {};
    bool sustained_[128] = {};
    bool sustain_ = false;
    float target1_ = 48.0f, target2_ = 48.0f, cv1_ = 48.0f, cv2_ = 48.0f;
    float velocity_ = 1.0f, bend_ = 0.0f, wheelTarget_ = 0.0f, pressTarget_ = 0.0f;
};

MPC_PLUGIN_ENTRY(Pollywox)
