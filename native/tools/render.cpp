// pollywox-render - offline renderer and benchmark for the plugin (no audio device).
//
//   pollywox-render <plugin.so> <out.wav|-> [--program N] [--set "Name=plain"]...
//                   [--seq "note:start:len[,note:start:len...]"] [--seconds S]
//                   [--block N] [--rate R]
//
// --seq times are in seconds; default: note 48 from 0.1 s to 1.5 s.
// --set takes the parameter NAME as shown on the MPC and a plain value (choices by index).
// Prints the average cost per output sample, so models can be compared on the desktop.

#include "mpc_vst2_abi.h"

#include <dlfcn.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

VstIntPtr hostCb(AEffect*, VstInt32 op, VstInt32, VstIntPtr, void*, float)
{
    if (op == audioMasterVersion) return 2400;
    return 0;
}

struct Note { int note; double start, len; };

void writeWav(const char* path, const std::vector<float>& l, const std::vector<float>& r, int rate)
{
    FILE* f = std::fopen(path, "wb");
    if (!f) { std::perror(path); return; }
    const uint32_t n = (uint32_t)l.size();
    const uint32_t dataBytes = n * 2 * 2;
    auto w32 = [&](uint32_t v) { std::fwrite(&v, 4, 1, f); };
    auto w16 = [&](uint16_t v) { std::fwrite(&v, 2, 1, f); };
    std::fwrite("RIFF", 1, 4, f); w32(36 + dataBytes); std::fwrite("WAVEfmt ", 1, 8, f);
    w32(16); w16(1); w16(2); w32((uint32_t)rate); w32((uint32_t)rate * 4); w16(4); w16(16);
    std::fwrite("data", 1, 4, f); w32(dataBytes);
    for (uint32_t i = 0; i < n; ++i)
        for (float s : {l[i], r[i]})
        {
            const float c = std::max(-1.0f, std::min(1.0f, s));
            w16((uint16_t)(int16_t)std::lround(c * 32767.0f));
        }
    std::fclose(f);
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 3) { std::fprintf(stderr, "usage: %s plugin.so out.wav [options]\n", argv[0]); return 1; }
    const char* plugPath = argv[1];
    const char* outPath = argv[2];
    int program = -1, block = 128;
    double seconds = 2.0, rate = 44100.0;
    std::vector<std::pair<std::string, float>> sets;
    std::vector<Note> seq = {{48, 0.1, 1.4}};
    for (int i = 3; i < argc; ++i)
    {
        std::string a = argv[i];
        auto next = [&]() -> std::string { if (i + 1 >= argc) { std::fprintf(stderr, "missing value for %s\n", a.c_str()); std::exit(1); } return argv[++i]; };
        if (a == "--program") program = std::atoi(next().c_str());
        else if (a == "--seconds") seconds = std::atof(next().c_str());
        else if (a == "--block") block = std::atoi(next().c_str());
        else if (a == "--rate") rate = std::atof(next().c_str());
        else if (a == "--set")
        {
            std::string s = next();
            const size_t eq = s.find('=');
            if (eq == std::string::npos) { std::fprintf(stderr, "--set needs Name=value\n"); return 1; }
            sets.push_back({s.substr(0, eq), (float)std::atof(s.c_str() + eq + 1)});
        }
        else if (a == "--seq")
        {
            seq.clear();
            std::string s = next();
            size_t p = 0;
            while (p < s.size())
            {
                size_t c = s.find(',', p);
                if (c == std::string::npos) c = s.size();
                Note nn{};
                if (std::sscanf(s.substr(p, c - p).c_str(), "%d:%lf:%lf", &nn.note, &nn.start, &nn.len) == 3) seq.push_back(nn);
                p = c + 1;
            }
        }
        else { std::fprintf(stderr, "unknown option %s\n", a.c_str()); return 1; }
    }

    void* lib = dlopen(plugPath, RTLD_NOW | RTLD_LOCAL);
    if (!lib) { std::fprintf(stderr, "%s\n", dlerror()); return 1; }
    auto entry = (AEffect* (*)(audioMasterCallback))dlsym(lib, "VSTPluginMain");
    if (!entry) { std::fprintf(stderr, "no VSTPluginMain\n"); return 1; }
    AEffect* e = entry(hostCb);
    if (!e) return 1;
    auto call = [&](VstInt32 op, VstInt32 idx, VstIntPtr val, void* ptr, float opt) { return e->dispatcher(e, op, idx, val, ptr, opt); };
    call(effOpen, 0, 0, nullptr, 0);
    call(effSetSampleRate, 0, 0, nullptr, (float)rate);
    call(effSetBlockSize, 0, block, nullptr, 0);
    if (program >= 0) call(effSetProgram, 0, program, nullptr, 0);

    // Plain values are applied through the parameter's own text: find the normalised value whose
    // display text parses closest to the request (works for every mapping: log, skew, choice).
    for (auto& s : sets)
    {
        int idx = -1;
        for (int p = 0; p < e->numParams; ++p)
        {
            char name[256] = {0};
            call(effGetParamName, p, 0, name, 0);
            if (s.first == name) { idx = p; break; }
        }
        if (idx < 0) { std::fprintf(stderr, "no parameter named '%s'\n", s.first.c_str()); return 1; }
        auto display = [&](float v) {
            e->setParameter(e, idx, v);
            char t[256] = {0};
            call(effGetParamDisplay, idx, 0, t, 0);
            return std::string(t);
        };
        auto numeric = [](const std::string& t) {        // the whole text is one number
            if (t.empty()) return false;
            char* end = nullptr;
            std::strtod(t.c_str(), &end);
            return end != t.c_str() && *end == '\0';
        };
        std::vector<std::string> labels;          // distinct texts across the range (choices)
        bool isChoice = false;
        for (int k = 0; k <= 200; ++k)
        {
            const std::string t = display(k / 200.0f);
            if (!numeric(t)) isChoice = true;
            if (labels.empty() || labels.back() != t) labels.push_back(t);
        }
        if (labels.size() > 32) isChoice = false;         // custom-formatted continuous parameter
        float best = 0.0f;
        if (isChoice)
        {
            const int n = (int)labels.size();
            best = n > 1 ? std::max(0.0f, std::min(1.0f, s.second / (float)(n - 1))) : 0.0f;
        }
        else
        {
            float bestErr = 1e30f;
            for (int k = 0; k <= 4000; ++k)
            {
                const float v = k / 4000.0f;
                const float err = std::fabs((float)std::atof(display(v).c_str()) - s.second);
                if (err < bestErr) { bestErr = err; best = v; }
            }
        }
        const std::string txt = display(best);
        std::fprintf(stderr, "set %-12s -> %s\n", s.first.c_str(), txt.c_str());
    }

    call(effMainsChanged, 0, 1, nullptr, 0);
    const long total = (long)(seconds * rate);
    std::vector<float> L(total), R(total);
    std::vector<float> bl(block), br(block);
    struct Ev { long frame; unsigned char st, d1, d2; };
    std::vector<Ev> evs;
    for (const Note& nn : seq)
    {
        evs.push_back({(long)(nn.start * rate), 0x90, (unsigned char)nn.note, 100});
        evs.push_back({(long)((nn.start + nn.len) * rate), 0x80, (unsigned char)nn.note, 0});
    }
    std::sort(evs.begin(), evs.end(), [](const Ev& a, const Ev& b) { return a.frame < b.frame; });
    size_t evi = 0;
    double ns = 0.0;
    for (long pos = 0; pos < total; pos += block)
    {
        const int n = (int)std::min<long>(block, total - pos);
        std::vector<VstMidiEvent> mev;
        while (evi < evs.size() && evs[evi].frame < pos + n)
        {
            VstMidiEvent m{};
            m.type = kVstMidiType; m.byteSize = sizeof(VstMidiEvent);
            m.deltaFrames = (VstInt32)std::max<long>(0, evs[evi].frame - pos);
            m.midiData[0] = (char)evs[evi].st; m.midiData[1] = (char)evs[evi].d1; m.midiData[2] = (char)evs[evi].d2;
            mev.push_back(m);
            ++evi;
        }
        std::vector<unsigned char> buf(sizeof(VstEvents) + sizeof(VstEvent*) * (mev.size() + 2));
        VstEvents* ve = (VstEvents*)buf.data();
        ve->numEvents = (VstInt32)mev.size();
        for (size_t k = 0; k < mev.size(); ++k) ve->events[k] = (VstEvent*)&mev[k];
        call(effProcessEvents, 0, 0, ve, 0);
        float* outs[2] = {bl.data(), br.data()};
        std::fill(bl.begin(), bl.end(), 0.0f);
        std::fill(br.begin(), br.end(), 0.0f);
        const auto t0 = std::chrono::steady_clock::now();
        e->processReplacing(e, nullptr, outs, n);
        ns += std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count();
        std::copy(bl.begin(), bl.begin() + n, L.begin() + pos);
        std::copy(br.begin(), br.begin() + n, R.begin() + pos);
    }
    float peak = 0.0f;
    double rms = 0.0;
    for (long i = 0; i < total; ++i) { peak = std::max(peak, std::fabs(L[i])); rms += (double)L[i] * L[i]; }
    rms = std::sqrt(rms / std::max<long>(1, total));
    std::printf("%.1f ns/sample (%.2f%% of real time), peak %.2f dBFS, rms %.2f dBFS\n", ns / total,
                100.0 * ns / total * rate * 1e-9, 20.0 * std::log10(peak + 1e-12), 20.0 * std::log10(rms + 1e-12));
    if (std::strcmp(outPath, "-") != 0) writeWav(outPath, L, R, (int)rate);
    call(effMainsChanged, 0, 0, nullptr, 0);
    call(effClose, 0, 0, nullptr, 0);
    return 0;
}
