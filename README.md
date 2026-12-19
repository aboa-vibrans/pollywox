# Pollywox — Aboa Vibrans

A recreation of the **Polivoks** (ЭМС «Поливокс»), the duophonic analogue synthesizer made in the USSR from 1982, as an instrument plugin for Akai MPC / Force standalone hardware. The sound engine is a set of circuit-derived models of the original's blocks, worked out from the factory schematics ([archive.org: synthmanual-polivoks-schematics](https://archive.org/details/synthmanual-polivoks-schematics)). The photoreal panel is rendered with the Blender pipeline from Suosikki (`../suosikki/`).

Built with the MPC Plugin SDK in `../mpc-plugin-builder-sdk/`. Pollywox is an independent homage: it uses no code, samples or artwork from the original or its maker.

## What the build produces

| Output | What it is |
|---|---|
| `build/Aboa Vibrans - VST - Pollywox/` | The MPC / Force plugin folder: arm32 + arm64 `.so`, `plugin.json`, `version.xml`, `Plugin Skins/`. Copy it into `VST2 Plugins/` on the MPC's drive. |
| `build/linux/vst/Pollywox/` | A native Linux VST2 (`pollywox.so`) with an editor window that draws the same rendered art, plus its `pollywox-ui/` asset folder. |
| `build/linux/pollywox-host` | Standalone test host: editor window, on-screen and computer-keyboard piano, preset switching, SDL2 audio, ALSA MIDI input. |
| `build/linux/pollywox-render` | Offline renderer and benchmark: sets parameters by name, plays a note sequence, writes a WAV, prints the CPU cost per sample. |
| `build/linux/pollywox-snapshot` | Renders the editor offscreen to PNG (`make check-ui`). |

On the MPC the plugin needs MPC OS 3.10.1 or later, with **Preferences → Enhancements → Enable Enhancements** and **External Plugin Support** switched on.

## Commands

```
make              # art + MPC folder + native VST and host
make art          # render the UI with Blender (incremental; QUICK=1 for fast drafts, FORCE=1 to redo all)
make mpc          # MPC / Force plugin folder (SDK build.py + validator)
make native       # Linux VST2 + host + snapshot tool + offline renderer
make run          # start the host
make test         # SDK host simulator checks
make demo         # render every built-in program to build/demo/*.wav
make check-ui     # offscreen editor snapshots -> build/snapshots/
make install-vst  # copy the Linux VST to ~/.vst/Pollywox
make package      # zip of the MPC folder
```

Requirements are the same as Suosikki's: Blender 4.x, Python 3 with Pillow and numpy, CMake + Ninja, dev packages for X11, cairo, SDL2 and ALSA.

## The panel (three pages, Q-Links in columns of four)

Each page has up to four sections, and each section is one Q-Link column of four controls, in top-to-bottom order. Touching a control banks the Q-Links to its page; a double tap opens the value overlay. The panel is printed in Russian like the original. The MPC shows the English parameter names when a control is touched.

**GEN**: generators, mixer, modulator

| Q-Link column | 1 (top) | 2 | 3 | 4 (bottom) |
|---|---|---|---|---|
| ГЕНЕРАТОР I (generator I) | Gen1 Range «Регистр» 32'…2' | Gen1 Wave «Форма» | Gen1 Mod «Модуляция» | Tune «Строй» |
| ГЕНЕРАТОР II (generator II) | Gen2 Range | Gen2 Wave | Gen2 Mod | Gen2 Detune «Расстройка» |
| МИКШЕР (mixer) | Mix Gen1 «I» | Mix Gen2 «II» | Mix Noise «Шум» | Volume «Громк.» |
| МОДУЛЯТОР (modulator) | Mod Rate «Частота» | Mod Shape «Режим» | Wheel Mod «Колесо» | Press Mod «Нажим» |

**FILTER**: filter, the two envelope generators, amplifier and mode switches

| Q-Link column | 1 | 2 | 3 | 4 |
|---|---|---|---|---|
| ФИЛЬТР (filter) | Cutoff «Частота среза» | Resonance «Резонанс» | Filter Mod «Модуляция» | Filter Env «Огибающая» |
| ОГИБАЮЩАЯ Ф (filter envelope) | F Attack «Атака» | F Decay «Затухание» | F Pedestal «Пьедестал» | F Release «Послезвучание» |
| ОГИБАЮЩАЯ У (amplifier envelope) | A Attack | A Decay | A Pedestal | A Release |
| УСИЛИТЕЛЬ (amplifier) | Amp Mod «Модуляция» | Filter Mode ФНЧ / ППФ (LP / BP) | F Env Mode | A Env Mode |

**KEYS**: keyboard and the MPC-specific performance controls

| Q-Link column | 1 | 2 | 3 | 4 |
|---|---|---|---|---|
| КЛАВИАТУРА (keyboard) | Keys: 1 voice / glissando / 2 voices | Glide «Глиссандо» | Bend Range | Kbd Track (filter) |
| ИСПОЛНЕНИЕ (performance) | Vel > Amp | Vel > Filter | Note Prio (low / last) | Drift |

Envelope modes: the trapezoid icon is the full cycle (attack, decay to the pedestal while the key is held, release); Λ is attack then decay to zero. Wheel, pressure, velocity, bend range, note priority and drift are additions for the MPC: the original has none of them. At their defaults (velocity 0, low-note priority) Pollywox plays like the original.

## How the original works, and what the models keep

The schematic set has an interconnect sheet (blocks У1–У9 and the panel pots and switches) and one sheet per block. Component values and the notes on them (*whole numbers in ohms, "к" in kilohms, decimal fractions in megohms / microfarads*) are what the models below are built from. Each model's source file carries the full derivation in its header comment.

### Generators У2 / У3 — `src/polivoks/vco.h`
- **CV summer and exponential converter:** A1/A2 (КР140УД8Б) sum the register, tune and modulation voltages into a matched transistor pair in a К198НТ1А array; A3 holds the reference current.
- **Sawtooth core:** the converter's current charges C5 (5600 pF), and the comparator A7 fires a transistor reset (V5–V7). The ramp is 0…+10 V. *Model:* a phase-accumulator core whose period includes a constant reset dead time, so pitch sags by a few cents at the top of the range. The reset step is band-limited with PolyBLEP.
- **Triangle:** A9 with diodes V3/V4 is a precision full-wave rectifier of the AC-coupled saw. A rectified saw is a triangle at the same frequency with its corners at mid-ramp and at the reset; the model generates exactly that.
- **Pulse:** A10 compares the saw with a reference chosen by «Форма» through three trimmers: a square and two narrower pulses, ±12 V. *Model:* comparator on the ramp with BLEP-corrected edges, and DC removed as by the output coupling capacitor.
- **Register switch:** five positions, 32'–2' (resistor ladder R49–R53).

### Filter У4 — `src/polivoks/vcf.h`
The heart of the instrument's sound.
- **Control path:** A1 + V1 form an exponential current source. The control current flows through R2 (3k) with V1's base-emitter junction across it, and V1's collector current becomes the *bias (set) current* of two **К140УД12** programmable op-amps, fed through R5/R8 (110k, which also cap it).
- **The integrators:** A2 and A3 run *open loop*. Their gain-bandwidth, slew rate and input-stage tail current all scale with the set current, so each one is effectively an OTA driving its internal compensation capacitor: an integrator.
- **The loop:** 47k/1k dividers feed the inputs. A3's low-pass output returns to A2's input node, and the «Резонанс» pot (R89, with R54 47k) feeds the band-pass output back to set the damping. «ФНЧ/ППФ» picks the low-pass or band-pass output.
- **Model:** two tanh-input integrators, saturating at ~2.6 V of signal (50 × 2 V_T) and clipping at the ±12.5 V rails. They are solved with trapezoidal zero-delay feedback at 2× the host rate.
- **Excess phase:** the op-amps' second pole is modelled as an anti-damping term (by Routh-Hurwitz, ~1/M of the damping) that shrinks as the input stages saturate. This is why the filter self-oscillates near the top of the resonance pot and settles there by itself: an almost clean sine just past the threshold, louder, more triangular and lower in pitch further up.
- **Coupling:** a ~15 Hz input coupling (0.22 µF into ~48k) is included.

Measured on the model (`pollywox-render`):
- At 0 % resonance: −3.0 dB at the set cutoff and 12 dB/oct beyond it.
- Resonance peaks: +6 dB at 50 %, +18 dB at 80 %, +31 dB at 90 %.
- Self-oscillation starts at ~93 % and follows the keyboard at about an octave per octave at 100 % tracking.

### Envelope generators (on boards У4 and У5) — `src/polivoks/envelope.h`
- **Timing:** C1 = 5 µF, buffered to 0…+6 V.
- **Attack:** charges from the +12 V side through R9 (200 Ω) and «Атака» (1 MΩ). Comparator A5 ends it at the +6 V peak, so it is the first half of an RC curve towards +12 V: concave and fairly linear.
- **Decay:** «Затухание» discharges towards the «Пьедестал» (sustain) voltage.
- **Release:** «Послезвучание» discharges towards 0 on key-up.
- **Mode switch:** S55, trapezoid or Λ.
- **Times:** attack 1 ms–3.5 s to the peak (200 Ω … 1 MΩ × 5 µF). Decay and release 10 ms–15 s to within 5 % of the target. The original decay minimum is ~65 ms (R10, 4.3k); Pollywox allows shorter for percussive patches.

### Amplifier У5 — `src/polivoks/vca.h`
- **Circuit:** two К118УД1 long-tailed pairs, each with a 20k/200 Ω (1/100) input divider and an op-amp converting the differential output to single-ended. Stage 1's tail current carries the modulation (tremolo); stage 2's comes from the amplifier envelope.
- **Model:** two cascaded I_tail · tanh(v / 5.2 V) stages. Clean at normal levels, they round off the big resonant peaks the filter can produce.

### Modulator У7 — `src/polivoks/modulator.h`
- **Noise:** a reverse-biased transistor (V1) amplified to audio noise for the mixer.
- **Control noise:** the same noise low-passed by R7/C5 (~190 Hz) and amplified as a fast random wobble.
- **LFO:** a Schmitt-trigger/integrator pair (A5/A6) giving triangle and square, ±1.5 V.
- **Random:** a JFET sample-and-hold (V3, C6, A4) that samples the control noise on each LFO edge.
- **«Режим» (S58):** picks triangle, square, random or noise for the modulation bus, which feeds both generators' pitch, the filter cutoff and the amplifier.

### Keyboard У1, mixer and output stage У6
- **Keyboard modes** (switch S49): 1 voice (both generators on the lowest key), glissando (1 voice with an RC slide on the CV, «Глиссандо» up to 3 s), 2 voices (generator I on the lowest key, generator II on the highest). Every key press re-triggers both envelopes from their current level, and the CV holds its last value after the keys are released.
- **Mixer:** a unity inverting summer (22k/22k) for the generators, noise and external input (the external input is not available on the MPC).
- **Output stage:** an op-amp with a push-pull pair (gain 2). It is modelled as a coupling capacitor and a soft limit above 0.9 of full scale.

### Estimated rather than read from the sheets
The scans are low resolution, and some parts of the circuit could not be read unambiguously:
- the two narrow pulse widths (25 % and 10 % here);
- the depth ranges of the modulation pots;
- the LFO rate range (0.1–40 Hz here);
- the exact cutoff-CV scaling;
- the input resistor of the filter;
- the excess-phase ratio of the К140УД12 (M ≈ 9).

These constants are named in the source, next to the reasoning behind them. Calibrating them against a real instrument, or against SPICE runs of the К140УД12 macromodel (it behaves like an LM4250 / µA776), would be the next step; see "Possible next steps".

## CPU

Generators, mixer and filter run at 2× (88.2 kHz). A 10-coefficient polyphase IIR half-band filter (flat to 21 kHz, > 120 dB rejection above 24.3 kHz) decimates. Envelopes, the modulator and the amplifier run at 44.1 kHz, and pitch and cutoff CVs every 4 samples.

On the desktop (`make demo`) one instance costs 150–200 ns per sample, 0.7–0.9 % of a core. By the SDK's rule of thumb (× 15–25 for a Cortex-A17) that is roughly 10–20 % of a core on the 32-bit MPCs and far less on the 64-bit ones. That is an estimate, not yet measured on hardware. Pollywox is monophonic/duophonic, so this is the whole instrument: one instance per track.

## Layout and art

`ui/styles.json` and `ui/layout.json` are rendered by `tools/render_art.py` with the Blender modules in `blender/panel_art/` (copied from Suosikki). Additions for this project:
- **Rotary selectors:** a knob style with one frame per position (`"frames": 5`, a narrow `"sweep"`) and per-widget `"positions"` labels printed at each detent.
- **Printed icons:** any label or position written `"@tri"`, `"@saw"`, `"@square"`, `"@pulse"`, `"@narrow"`, `"@random"`, `"@noise"`, `"@trap"` or `"@ad"` prints a small waveform or envelope icon instead of text.
- **Toggle titles:** a `"title"` printed above a toggle.

New parameters go at the **end** of the list in `src/Pollywox.cpp`: indices and ids are permanent once projects exist.

## Possible next steps

- Calibrate the estimated constants listed above: SPICE (ngspice) runs of the filter with a К140УД12/LM4250 macromodel, or measurements of a real Polivoks.
- Measure the CPU on a 32-bit MPC. If it is too high, offer a 1× "eco" mode for the filter.
- An external audio input to the mixer (the original has one); this needs the plugin to declare inputs.

## Licences

Lato fonts (`art/fonts/`): SIL Open Font License 1.1. The studio HDRI comes with Blender. The half-band coefficient design follows the published elliptic half-band method (Valenzuela & Constantinides). Everything else in the repository belongs to Aboa Vibrans.
