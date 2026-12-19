// pollywox-host - a small native Linux VST2 host for testing Pollywox (or any VST2 instrument).
//
//   pollywox-host [plugin.so] [--rate 44100] [--block 256] [--no-midi] [--no-state] [--list-midi]
//                 [--text-scale 1.4]   (host bar + editor tabs/bubble; also $POLLYWOX_TEXT_SCALE)
//
// * Opens the plugin's editor in a window, with a host bar underneath: an
//   on-screen keyboard, the preset selector and an output meter.
// * Audio through SDL2 (PulseAudio / PipeWire / ALSA), MIDI from every hardware
//   MIDI source via the ALSA sequencer (and anything connected to the
//   "Pollywox Host" port), plus the computer keyboard as a piano:
//       Z S X D C V G B H N J M ,   lower octave     Q 2 W 3 E R 5 T 6 Y 7 U I   upper octave
//       Left / Right: octave down / up      PageUp / PageDown: previous / next preset
//       Space: all notes off               Escape: quit
// * The plugin state (chunk) is saved to ~/.config/pollywox-host/<uid>.state on
//   exit and restored on the next start (--no-state to skip).
//
// Default plugin: <this executable's folder>/vst/Pollywox/pollywox.so

#include "mpc_vst2_abi.h"

#include <SDL2/SDL.h>
#include <X11/XKBlib.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <alsa/asoundlib.h>
#include <cairo-xlib.h>
#include <cairo.h>
#include <dlfcn.h>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <sstream>
#include <thread>
#include <vector>

namespace {

// ---------------------------------------------------------------------------
// globals shared by the audio, MIDI and GUI threads
// ---------------------------------------------------------------------------

AEffect* gFx = nullptr;
std::atomic<double> gSampleRate{44100.0};
std::atomic<int> gBlock{256};
std::atomic<double> gSamplePos{0.0};
std::atomic<float> gPeakL{0.0f}, gPeakR{0.0f};
std::atomic<bool> gNotes[128];
std::mutex gFxMutex;        // serialises dispatcher calls that must not overlap processing (programs, state)

struct Midi { uint8_t b[3]; };
std::mutex gMidiMutex;
std::vector<Midi> gMidiQueue;

void pushMidi(uint8_t a, uint8_t b, uint8_t c)
{
    std::lock_guard<std::mutex> lock(gMidiMutex);
    gMidiQueue.push_back({{a, b, c}});
    if ((a & 0xF0) == 0x90 && c > 0) gNotes[b & 127] = true;
    else if ((a & 0xF0) == 0x80 || ((a & 0xF0) == 0x90 && c == 0)) gNotes[b & 127] = false;
}

VstIntPtr VSTCALLBACK_host(AEffect* fx, VstInt32 opcode, VstInt32 index, VstIntPtr value, void* ptr, float opt)
{
    (void)fx; (void)index; (void)value; (void)opt;
    static VstTimeInfo ti;
    switch (opcode)
    {
        case audioMasterVersion: return 2400;
        case audioMasterGetTime:
            std::memset(&ti, 0, sizeof(ti));
            ti.sampleRate = gSampleRate;
            ti.samplePos = gSamplePos;
            ti.tempo = 120.0;
            ti.ppqPos = gSamplePos / gSampleRate * 2.0;
            ti.timeSigNumerator = 4;
            ti.timeSigDenominator = 4;
            ti.flags = kVstTempoValid | kVstPpqPosValid | kVstTimeSigValid | kVstTransportPlaying;
            return (VstIntPtr)&ti;
        case audioMasterGetSampleRate: return (VstIntPtr)gSampleRate.load();
        case audioMasterGetBlockSize: return gBlock;
        case audioMasterGetCurrentProcessLevel: return 0;
        case audioMasterGetVendorString: std::strcpy((char*)ptr, "Aboa Vibrans"); return 1;
        case audioMasterGetProductString: std::strcpy((char*)ptr, "Pollywox Host"); return 1;
        case audioMasterGetVendorVersion: return 1000;
        case audioMasterCanDo:
        {
            const char* s = (const char*)ptr;
            if (!s) return 0;
            if (!std::strcmp(s, "sendVstEvents") || !std::strcmp(s, "sendVstMidiEvent") ||
                !std::strcmp(s, "sendVstTimeInfo") || !std::strcmp(s, "sizeWindow")) return 1;
            return 0;
        }
        case audioMasterAutomate: case audioMasterBeginEdit: case audioMasterEndEdit:
        case audioMasterUpdateDisplay: case audioMasterIOChanged: case audioMasterIdle:
            return 0;
        default: return 0;
    }
}

VstIntPtr call(VstInt32 op, VstInt32 index = 0, VstIntPtr value = 0, void* ptr = nullptr, float opt = 0.0f)
{
    return gFx->dispatcher(gFx, op, index, value, ptr, opt);
}

// ---------------------------------------------------------------------------
// audio
// ---------------------------------------------------------------------------

std::vector<float> gIn[2], gOut[16];
std::vector<VstMidiEvent> gEvents;
std::vector<char> gEventsStorage;

void audioCallback(void*, Uint8* stream, int len)
{
    float* out = reinterpret_cast<float*>(stream);
    const int frames = len / (int)(2 * sizeof(float));
    std::unique_lock<std::mutex> fxLock(gFxMutex, std::try_to_lock);
    if (!fxLock.owns_lock()) { std::memset(stream, 0, (size_t)len); return; }

    // MIDI for this block
    std::vector<Midi> midi;
    {
        std::unique_lock<std::mutex> lock(gMidiMutex, std::try_to_lock);
        if (lock.owns_lock()) { midi.swap(gMidiQueue); }
    }
    if (!midi.empty())
    {
        const size_t n = midi.size() > 512 ? 512 : midi.size();
        gEvents.assign(n, VstMidiEvent{});
        gEventsStorage.assign(sizeof(VstEvents) + n * sizeof(VstEvent*), 0);
        VstEvents* evs = reinterpret_cast<VstEvents*>(gEventsStorage.data());
        evs->numEvents = (VstInt32)n;
        for (size_t i = 0; i < n; ++i)
        {
            VstMidiEvent& e = gEvents[i];
            e.type = kVstMidiType;
            e.byteSize = sizeof(VstMidiEvent);
            e.deltaFrames = 0;
            e.midiData[0] = (char)midi[i].b[0];
            e.midiData[1] = (char)midi[i].b[1];
            e.midiData[2] = (char)midi[i].b[2];
            evs->events[i] = reinterpret_cast<VstEvent*>(&e);
        }
        call(effProcessEvents, 0, 0, evs);
    }

    const int nOut = gFx->numOutputs > 16 ? 16 : gFx->numOutputs;
    float* ins[2] = {gIn[0].data(), gIn[1].data()};
    float* outs[16];
    for (int c = 0; c < nOut; ++c)
    {
        if ((int)gOut[c].size() < frames) gOut[c].resize((size_t)frames);
        std::memset(gOut[c].data(), 0, sizeof(float) * (size_t)frames);
        outs[c] = gOut[c].data();
    }
    for (int c = 0; c < 2; ++c) if ((int)gIn[c].size() < frames) { gIn[c].assign((size_t)frames, 0.0f); ins[c] = gIn[c].data(); }
    gFx->processReplacing(gFx, ins, outs, frames);
    gSamplePos = gSamplePos + frames;

    float pl = 0, pr = 0;
    for (int i = 0; i < frames; ++i)
    {
        float l = nOut > 0 ? outs[0][i] : 0.0f;
        float r = nOut > 1 ? outs[1][i] : l;
        if (!std::isfinite(l)) l = 0;
        if (!std::isfinite(r)) r = 0;
        out[2 * i] = l;
        out[2 * i + 1] = r;
        pl = std::fmax(pl, std::fabs(l));
        pr = std::fmax(pr, std::fabs(r));
    }
    gPeakL = std::fmax(pl, gPeakL * 0.9f);
    gPeakR = std::fmax(pr, gPeakR * 0.9f);
}

// ---------------------------------------------------------------------------
// ALSA MIDI input
// ---------------------------------------------------------------------------

std::atomic<bool> gRunning{true};

void midiThread(bool autoconnect)
{
    snd_seq_t* seq = nullptr;
    if (snd_seq_open(&seq, "default", SND_SEQ_OPEN_INPUT, 0) < 0) { std::fprintf(stderr, "host: no ALSA sequencer, MIDI input off\n"); return; }
    snd_seq_set_client_name(seq, "Pollywox Host");
    int port = snd_seq_create_simple_port(seq, "MIDI In", SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE,
                                          SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);
    if (autoconnect)
    {
        snd_seq_client_info_t* ci; snd_seq_port_info_t* pi;
        snd_seq_client_info_alloca(&ci); snd_seq_port_info_alloca(&pi);
        snd_seq_client_info_set_client(ci, -1);
        while (snd_seq_query_next_client(seq, ci) >= 0)
        {
            int client = snd_seq_client_info_get_client(ci);
            if (client == SND_SEQ_CLIENT_SYSTEM || client == snd_seq_client_id(seq)) continue;
            snd_seq_port_info_set_client(pi, client);
            snd_seq_port_info_set_port(pi, -1);
            while (snd_seq_query_next_port(seq, pi) >= 0)
            {
                unsigned caps = snd_seq_port_info_get_capability(pi);
                unsigned type = snd_seq_port_info_get_type(pi);
                if ((caps & (SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ)) != (SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ)) continue;
                if (!(type & SND_SEQ_PORT_TYPE_HARDWARE)) continue;
                if (snd_seq_connect_from(seq, port, client, snd_seq_port_info_get_port(pi)) == 0)
                    std::fprintf(stderr, "host: MIDI from %s:%s\n", snd_seq_client_info_get_name(ci), snd_seq_port_info_get_name(pi));
            }
        }
    }
    int npfd = snd_seq_poll_descriptors_count(seq, POLLIN);
    std::vector<pollfd> pfd((size_t)npfd);
    snd_seq_poll_descriptors(seq, pfd.data(), (unsigned)npfd, POLLIN);
    while (gRunning)
    {
        if (poll(pfd.data(), (nfds_t)npfd, 100) <= 0) continue;
        snd_seq_event_t* ev = nullptr;
        while (snd_seq_event_input(seq, &ev) >= 0 && ev)
        {
            switch (ev->type)
            {
                case SND_SEQ_EVENT_NOTEON: pushMidi((uint8_t)(0x90 | ev->data.note.channel), ev->data.note.note, ev->data.note.velocity); break;
                case SND_SEQ_EVENT_NOTEOFF: pushMidi((uint8_t)(0x80 | ev->data.note.channel), ev->data.note.note, 0); break;
                case SND_SEQ_EVENT_CONTROLLER: pushMidi((uint8_t)(0xB0 | ev->data.control.channel), (uint8_t)ev->data.control.param, (uint8_t)ev->data.control.value); break;
                case SND_SEQ_EVENT_PITCHBEND:
                {
                    int v = ev->data.control.value + 8192;
                    pushMidi((uint8_t)(0xE0 | ev->data.control.channel), (uint8_t)(v & 127), (uint8_t)((v >> 7) & 127));
                    break;
                }
                case SND_SEQ_EVENT_CHANPRESS: pushMidi((uint8_t)(0xD0 | ev->data.control.channel), (uint8_t)ev->data.control.value, 0); break;
                default: break;
            }
            if (snd_seq_event_input_pending(seq, 0) == 0) break;
        }
    }
    snd_seq_close(seq);
}

// ---------------------------------------------------------------------------
// host bar (keyboard, presets, meter)
// ---------------------------------------------------------------------------

const int kBarH = 112;                   // unscaled; everything in the bar is drawn at gUiScale
double gUiScale = 1.0;
int barH() { return (int)(kBarH * gUiScale + 0.5); }
int gOctave = 4;                 // C4 = MIDI 60 at the left of the lower row
int gMouseNote = -1;

const int kWhiteKeys = 29;       // C3 .. D7 on screen
const int kFirstNote = 48;

bool isBlack(int n) { int k = n % 12; return k == 1 || k == 3 || k == 6 || k == 8 || k == 10; }

struct KeyRect { int note; double x, y, w, h; bool black; };

std::vector<KeyRect> keyLayout(double x0, double y0, double width, double height)
{
    std::vector<KeyRect> keys;
    const double ww = width / kWhiteKeys;
    int white = 0;
    for (int n = kFirstNote; white < kWhiteKeys; ++n)
        if (!isBlack(n)) keys.push_back({n, x0 + white++ * ww, y0, ww, height, false});
    white = 0;
    for (int n = kFirstNote; white < kWhiteKeys; ++n)
    {
        if (!isBlack(n)) { ++white; continue; }
        keys.push_back({n, x0 + white * ww - ww * 0.32, y0, ww * 0.64, height * 0.6, true});
    }
    return keys;
}

std::string programName()
{
    char name[64] = {0};
    call(effGetProgramName, 0, 0, name);
    int n = gFx->numPrograms;
    int cur = (int)call(effGetProgram);
    char buf[128];
    std::snprintf(buf, sizeof(buf), "%d/%d  %s", cur + 1, n, name);
    return buf;
}

void setProgram(int delta)
{
    std::lock_guard<std::mutex> lock(gFxMutex);
    int n = gFx->numPrograms;
    if (n <= 0) return;
    int cur = (int)call(effGetProgram);
    call(effSetProgram, 0, ((cur + delta) % n + n) % n);
}

void drawBarUnscaled(cairo_t* cr, int w, int y0)
{
    cairo_rectangle(cr, 0, y0, w, kBarH);
    cairo_set_source_rgb(cr, 0.10, 0.10, 0.11);
    cairo_fill(cr);
    cairo_select_font_face(cr, "Lato", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
    // preset selector
    cairo_set_font_size(cr, 17);
    cairo_set_source_rgb(cr, 0.72, 0.71, 0.68);
    cairo_move_to(cr, 14, y0 + 24);
    cairo_show_text(cr, "PRESET  (PgUp / PgDn)");
    cairo_set_source_rgb(cr, 0.16, 0.16, 0.17);
    cairo_rectangle(cr, 14, y0 + 32, 262, 38);
    cairo_fill(cr);
    cairo_set_source_rgb(cr, 1.0, 0.6, 0.2);
    cairo_set_font_size(cr, 21);
    cairo_move_to(cr, 40, y0 + 59);
    cairo_show_text(cr, programName().c_str());
    // previous / next arrows (drawn: the toy font API has no glyph fallback)
    cairo_move_to(cr, 31, y0 + 41); cairo_line_to(cr, 21, y0 + 51); cairo_line_to(cr, 31, y0 + 61); cairo_close_path(cr);
    cairo_move_to(cr, 259, y0 + 41); cairo_line_to(cr, 269, y0 + 51); cairo_line_to(cr, 259, y0 + 61); cairo_close_path(cr);
    cairo_fill(cr);
    // octave + help
    cairo_set_font_size(cr, 15);
    cairo_set_source_rgb(cr, 0.72, 0.71, 0.68);
    char buf[160];
    std::snprintf(buf, sizeof(buf), "Octave C%d   (Left / Right)", gOctave);
    cairo_move_to(cr, 14, y0 + 96);
    cairo_show_text(cr, buf);
    // meter
    const double mx = w - 34;
    for (int c = 0; c < 2; ++c)
    {
        float pk = c == 0 ? gPeakL : gPeakR;
        double db = 20.0 * std::log10(std::fmax(pk, 1e-5f));
        double f = std::fmin(1.0, std::fmax(0.0, (db + 60.0) / 60.0));
        cairo_set_source_rgb(cr, 0.05, 0.05, 0.05);
        cairo_rectangle(cr, mx + c * 11, y0 + 10, 8, kBarH - 20);
        cairo_fill(cr);
        if (db > -0.5) cairo_set_source_rgb(cr, 1.0, 0.25, 0.2);
        else cairo_set_source_rgb(cr, 1.0, 0.6, 0.2);
        double hh = (kBarH - 20) * f;
        cairo_rectangle(cr, mx + c * 11, y0 + 10 + (kBarH - 20) - hh, 8, hh);
        cairo_fill(cr);
    }
    // keyboard
    auto keys = keyLayout(290, y0 + 8, w - 290 - 50, kBarH - 16);
    for (const KeyRect& k : keys)
    {
        const bool on = gNotes[k.note];
        if (k.black) cairo_set_source_rgb(cr, on ? 1.0 : 0.08, on ? 0.55 : 0.08, on ? 0.15 : 0.09);
        else cairo_set_source_rgb(cr, on ? 1.0 : 0.88, on ? 0.65 : 0.87, on ? 0.3 : 0.84);
        cairo_rectangle(cr, k.x + 0.5, k.y, k.w - 1, k.h);
        cairo_fill(cr);
        if (!k.black && k.note % 12 == 0)
        {
            cairo_set_source_rgb(cr, 0.3, 0.3, 0.3);
            cairo_set_font_size(cr, 14);
            std::snprintf(buf, sizeof(buf), "C%d", k.note / 12 - 1);
            cairo_move_to(cr, k.x + 3, k.y + k.h - 5);
            cairo_show_text(cr, buf);
        }
    }
}

int keyAtUnscaled(int w, int y0, double x, double y)
{
    auto keys = keyLayout(290, y0 + 8, w - 290 - 50, kBarH - 16);
    for (int pass = 0; pass < 2; ++pass)        // black keys are on top
        for (const KeyRect& k : keys)
            if (k.black == (pass == 0) && x >= k.x && x < k.x + k.w && y >= k.y && y < k.y + k.h) return k.note;
    return -1;
}

void drawBar(cairo_t* cr, int w, int y0)
{
    cairo_save(cr);
    cairo_translate(cr, 0, y0);
    cairo_scale(cr, gUiScale, gUiScale);
    drawBarUnscaled(cr, (int)(w / gUiScale), 0);
    cairo_restore(cr);
}

int keyAt(int w, int y0, double x, double y)
{
    return keyAtUnscaled((int)(w / gUiScale), 0, x / gUiScale, (y - y0) / gUiScale);
}

int noteForKey(KeySym ks)
{
    static const KeySym lower[] = {XK_z, XK_s, XK_x, XK_d, XK_c, XK_v, XK_g, XK_b, XK_h, XK_n, XK_j, XK_m, XK_comma};
    static const KeySym upper[] = {XK_q, XK_2, XK_w, XK_3, XK_e, XK_r, XK_5, XK_t, XK_6, XK_y, XK_7, XK_u, XK_i};
    for (int i = 0; i < 13; ++i)
    {
        if (ks == lower[i]) return 12 * (gOctave + 1) + i;
        if (ks == upper[i]) return 12 * (gOctave + 2) + i;
    }
    return -1;
}

// ---------------------------------------------------------------------------
// state persistence
// ---------------------------------------------------------------------------

std::string statePath()
{
    const char* home = std::getenv("HOME");
    if (!home) return "";
    std::string dir = std::string(home) + "/.config/pollywox-host";
    mkdir((std::string(home) + "/.config").c_str(), 0755);
    mkdir(dir.c_str(), 0755);
    char id[16];
    std::snprintf(id, sizeof(id), "%08x", (unsigned)gFx->uniqueID);
    return dir + "/" + id + ".state";
}

void loadState()
{
    std::ifstream f(statePath(), std::ios::binary);
    if (!f) return;
    std::vector<char> data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (!data.empty() && (gFx->flags & effFlagsProgramChunks))
        call(effSetChunk, 0, (VstIntPtr)data.size(), data.data());
}

void saveState()
{
    if (!(gFx->flags & effFlagsProgramChunks)) return;
    void* chunk = nullptr;
    VstIntPtr n = call(effGetChunk, 0, 0, &chunk);
    if (n <= 0 || !chunk) return;
    std::ofstream f(statePath(), std::ios::binary);
    f.write((const char*)chunk, n);
}

std::string exeDir()
{
    char buf[4096];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0) return ".";
    buf[n] = 0;
    std::string p = buf;
    return p.substr(0, p.rfind('/'));
}

} // namespace

int main(int argc, char** argv)
{
    std::string path = exeDir() + "/vst/Pollywox/pollywox.so";
    bool useMidi = true, useState = true;
    for (int i = 1; i < argc; ++i)
    {
        std::string a = argv[i];
        if (a == "--rate" && i + 1 < argc) gSampleRate = std::atof(argv[++i]);
        else if (a == "--block" && i + 1 < argc) gBlock = std::atoi(argv[++i]);
        else if (a == "--no-midi") useMidi = false;
        else if (a == "--no-state") useState = false;
        else if (a == "--text-scale" && i + 1 < argc)
        {
            // also hand it to the editor inside the plugin
            setenv("POLLYWOX_TEXT_SCALE", argv[++i], 1);
        }
        else if (a == "-h" || a == "--help")
        {
            std::printf("usage: %s [plugin.so] [--rate 44100] [--block 256] [--no-midi] [--no-state] [--text-scale 1.4]\n", argv[0]);
            return 0;
        }
        else path = a;
    }
    {
        // Same scale as the editor: --text-scale / $POLLYWOX_TEXT_SCALE, else "textScale" in the plugin's ui.json.
        double v = 0;
        if (const char* e = std::getenv("POLLYWOX_TEXT_SCALE")) v = std::atof(e);
        if (v <= 0)
        {
            std::string dir = path.substr(0, path.find_last_of('/') + 1);
            const char* ud = std::getenv("POLLYWOX_UI_DIR");
            std::ifstream f(ud ? std::string(ud) + "/ui.json" : dir + "pollywox-ui/ui.json");
            std::stringstream ss; ss << f.rdbuf();
            const std::string s = ss.str();
            size_t k = s.find("\"textScale\"");
            if (k != std::string::npos) { k = s.find(':', k); if (k != std::string::npos) v = std::atof(s.c_str() + k + 1); }
        }
        if (v > 0) gUiScale = std::fmax(0.5, std::fmin(v, 4.0));
    }
    XInitThreads();

    void* lib = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!lib) { std::fprintf(stderr, "host: cannot load %s: %s\n", path.c_str(), dlerror()); return 1; }
    using Entry = AEffect* (*)(audioMasterCallback);
    Entry entry = (Entry)dlsym(lib, "VSTPluginMain");
    if (!entry) entry = (Entry)dlsym(lib, "main");
    if (!entry) { std::fprintf(stderr, "host: %s has no VSTPluginMain\n", path.c_str()); return 1; }
    gFx = entry(&VSTCALLBACK_host);
    if (!gFx || gFx->magic != kEffectMagic) { std::fprintf(stderr, "host: plugin failed to initialise\n"); return 1; }

    char name[256] = {0}, vendor[256] = {0};
    call(effOpen);
    call(effGetEffectName, 0, 0, name);
    call(effGetVendorString, 0, 0, vendor);
    std::fprintf(stderr, "host: loaded %s by %s (%d params, %d programs, %d outputs)\n", name, vendor,
                 gFx->numParams, gFx->numPrograms, gFx->numOutputs);
    call(effSetSampleRate, 0, 0, nullptr, (float)gSampleRate);
    call(effSetBlockSize, 0, gBlock);
    if (useState) loadState();
    call(effMainsChanged, 0, 1);
    call(effStartProcess);

    // --- audio
    SDL_SetHint(SDL_HINT_AUDIO_DEVICE_APP_NAME, "Pollywox Host");
    if (SDL_Init(SDL_INIT_AUDIO) != 0) { std::fprintf(stderr, "host: SDL audio: %s\n", SDL_GetError()); return 1; }
    SDL_AudioSpec want{}, have{};
    want.freq = (int)gSampleRate;
    want.format = AUDIO_F32SYS;
    want.channels = 2;
    want.samples = (Uint16)gBlock.load();
    want.callback = audioCallback;
    SDL_AudioDeviceID dev = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
    if (!dev) { std::fprintf(stderr, "host: cannot open audio: %s\n", SDL_GetError()); return 1; }
    std::fprintf(stderr, "host: audio %d Hz, %d frames\n", have.freq, have.samples);
    SDL_PauseAudioDevice(dev, 0);

    std::thread midi;
    if (useMidi) midi = std::thread(midiThread, true);

    // --- window
    Display* dpy = XOpenDisplay(nullptr);
    if (!dpy) { std::fprintf(stderr, "host: no X display\n"); return 1; }
    int ew = 640, eh = 0;
    bool hasEditor = (gFx->flags & effFlagsHasEditor) != 0;
    if (hasEditor)
    {
        ERect* r = nullptr;
        if (call(effEditGetRect, 0, 0, &r) && r) { ew = r->right - r->left; eh = r->bottom - r->top; }
    }
    const int W = ew < 640 ? 640 : ew, H = eh + barH();
    Window win = XCreateSimpleWindow(dpy, DefaultRootWindow(dpy), 0, 0, (unsigned)W, (unsigned)H, 0, 0, 0);
    std::string title = std::string(name) + " - Pollywox Host";
    XStoreName(dpy, win, title.c_str());
    XSizeHints hints{};
    hints.flags = PMinSize | PMaxSize;
    hints.min_width = hints.max_width = W;
    hints.min_height = hints.max_height = H;
    XSetWMNormalHints(dpy, win, &hints);
    Atom wmDelete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(dpy, win, &wmDelete, 1);
    XSelectInput(dpy, win, ExposureMask | KeyPressMask | KeyReleaseMask | ButtonPressMask | ButtonReleaseMask |
                           PointerMotionMask | StructureNotifyMask);
    Bool detectable = False;
    XkbSetDetectableAutoRepeat(dpy, True, &detectable);
    XMapWindow(dpy, win);
    XSync(dpy, False);
    if (hasEditor) call(effEditOpen, 0, 0, (void*)(uintptr_t)win);

    cairo_surface_t* surf = cairo_xlib_surface_create(dpy, win, DefaultVisual(dpy, DefaultScreen(dpy)), W, H);
    bool keyHeld[256] = {false};
    auto lastDraw = std::chrono::steady_clock::now();
    bool quit = false;
    while (!quit)
    {
        bool redraw = false;
        while (XPending(dpy))
        {
            XEvent ev;
            XNextEvent(dpy, &ev);
            switch (ev.type)
            {
                case ClientMessage:
                    if ((Atom)ev.xclient.data.l[0] == wmDelete) quit = true;
                    break;
                case Expose: redraw = true; break;
                case KeyPress:
                case KeyRelease:
                {
                    KeySym ks = XLookupKeysym(&ev.xkey, 0);
                    const bool down = ev.type == KeyPress;
                    unsigned code = ev.xkey.keycode & 255;
                    if (down && keyHeld[code]) break;      // auto-repeat
                    keyHeld[code] = down;
                    if (down && ks == XK_Escape) { quit = true; break; }
                    if (down && ks == XK_Left && gOctave > 0) { --gOctave; redraw = true; break; }
                    if (down && ks == XK_Right && gOctave < 7) { ++gOctave; redraw = true; break; }
                    if (down && ks == XK_Prior) { setProgram(-1); redraw = true; break; }
                    if (down && ks == XK_Next) { setProgram(1); redraw = true; break; }
                    if (down && ks == XK_space)
                    {
                        pushMidi(0xB0, 123, 0);
                        for (auto& n : gNotes) n = false;
                        redraw = true;
                        break;
                    }
                    int note = noteForKey(ks);
                    if (note >= 0 && note < 128) { pushMidi(down ? 0x90 : 0x80, (uint8_t)note, down ? 100 : 0); redraw = true; }
                    break;
                }
                case ButtonPress:
                    if (ev.xbutton.button == 1 && ev.xbutton.y >= eh)
                    {
                        if (ev.xbutton.x < 280 * gUiScale)
                        {
                            const double by = (ev.xbutton.y - eh) / gUiScale;
                            if (by > 30 && by < 72) setProgram(ev.xbutton.x < 140 * gUiScale ? -1 : 1);
                        }
                        else
                        {
                            int n = keyAt(W, eh, ev.xbutton.x, ev.xbutton.y);
                            if (n >= 0)
                            {
                                int vel = 40 + (int)(87.0 * std::fmin(1.0, (ev.xbutton.y - eh) / (double)(barH() - 16 * gUiScale)));
                                pushMidi(0x90, (uint8_t)n, (uint8_t)std::min(127, vel));
                                gMouseNote = n;
                            }
                        }
                        redraw = true;
                    }
                    break;
                case MotionNotify:
                    if (gMouseNote >= 0 && (ev.xmotion.state & Button1Mask))
                    {
                        int n = keyAt(W, eh, ev.xmotion.x, ev.xmotion.y);
                        if (n >= 0 && n != gMouseNote)
                        {
                            pushMidi(0x80, (uint8_t)gMouseNote, 0);
                            pushMidi(0x90, (uint8_t)n, 100);
                            gMouseNote = n;
                            redraw = true;
                        }
                    }
                    break;
                case ButtonRelease:
                    if (ev.xbutton.button == 1 && gMouseNote >= 0)
                    {
                        pushMidi(0x80, (uint8_t)gMouseNote, 0);
                        gMouseNote = -1;
                        redraw = true;
                    }
                    break;
                default: break;
            }
        }
        auto now = std::chrono::steady_clock::now();
        if (redraw || now - lastDraw > std::chrono::milliseconds(40))
        {
            lastDraw = now;
            cairo_t* cr = cairo_create(surf);
            drawBar(cr, W, eh);
            cairo_destroy(cr);
            cairo_surface_flush(surf);
            XFlush(dpy);
        }
        if (hasEditor) call(effEditIdle);
        pollfd pfd{ConnectionNumber(dpy), POLLIN, 0};
        poll(&pfd, 1, 10);
    }

    if (hasEditor) call(effEditClose);
    cairo_surface_destroy(surf);
    XDestroyWindow(dpy, win);
    XCloseDisplay(dpy);
    gRunning = false;
    if (midi.joinable()) midi.join();
    SDL_CloseAudioDevice(dev);
    SDL_Quit();
    if (useState) saveState();
    call(effMainsChanged, 0, 0);
    call(effClose);
    dlclose(lib);
    return 0;
}
