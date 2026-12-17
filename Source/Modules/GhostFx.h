#pragma once
#include "ModuleBase.h"
#include <juce_dsp/juce_dsp.h>
#include <vector>
#include <array>
#include <cmath>
#include <cstdint>
#include <algorithm>

namespace sm
{
/** GHOST FX: one-knob creative vocal effects (pick an effect, set AMOUNT and MIX).
    Inspired by the "pick an effect and go" idea of Mors' Ghost Producer; every effect here is our own DSP chain. */
class GhostFx : public Module
{
public:
    enum Fx { Demon, Chipmunk, Twinkle, Voicemail, Robot, Whisper, DelayBus, ReverbBus, Swells, Crushed,
              Flutter, Flanger, Repeater, Evolve, Game, Creep, SplitDelay, CallResp, RevVerb, Chop, NoFx, kNumFx };

    explicit GhostFx (juce::AudioProcessorValueTreeState& s) : Module (s, "ghost")
    {
        fx = p ("fx"); amt = p ("amt"); mix = p ("mix"); out = p ("out"); fol = p ("fol"); sdSync = p ("sdsync"); sdNl = p ("sdnl"); sdNr = p ("sdnr"); sdMl = p ("sdml"); sdMr = p ("sdmr"); rbType = p ("rbtype"); rbTime = p ("rbtime"); rbOpen = p ("rbopen"); rbPre = p ("rbpre"); sdFb = p ("sdfb"); chDiv = p ("chdiv");
    }

    ~GhostFx() override { irPool.removeAllJobs (true, 4000); }

    void prepare (double sr, int maxBlock, int numCh) override
    {
        Module::prepare (sr, maxBlock, numCh);
        fs = (float) sr;
        for (auto& c : ch) c.prepare (fs);
        rev.prepare (fs); rev2.prepare (fs); revBus.prepare (fs);
        for (auto& v : rvBuf) v.assign ((size_t) (fs * 6.5f) + 8, 0.0f);
        for (auto& b : vocA) b.reset();
        for (auto& b : vocS) b.reset();
        setupVocoder();
        // Follow Signal (look-ahead reverse reverb): up to 8 s of latency
        maxLat = (int) (8.0 * sr);
        for (auto& v : fDry) v.assign ((size_t) (maxLat + maxBlock + 2), 0.0f);
        chopAtt = 1.0f - std::exp (-1.0f / (0.0015f * fs)); chopRel = 1.0f - std::exp (-1.0f / (0.003f * fs));
        dec = sr >= 176000.0 ? 8 : sr >= 88000.0 ? 4 : sr >= 32000.0 ? 2 : 1;
        irPool.removeAllJobs (true, 4000); irBusy = false; irReady = false;
        fConv.prepare ({ sr / dec, (juce::uint32) juce::jmax (1, maxBlock / dec + 2), 1 });
        fBuf.setSize (1, juce::jmax (1, maxBlock / dec + 2));
        const float fc = 0.42f * (float) sr / (float) dec;
        aaIn[0].set (0, fs, fc, 0.5412f); aaIn[1].set (0, fs, fc, 1.3066f); aaOut[0] = aaIn[0]; aaOut[1] = aaIn[1];
        apL.init ((int) (0.0031f * fs)); apR.init ((int) (0.0073f * fs));
        irLat = -1; irAmt = -1.0f; dPh = 0;
        reset();
    }

    int getLatencySamples() const override { return latS; }
    int getMaxLatencySamples() const override { return maxLat; }
    bool hasVariableLatency() const override { return true; }

    void updateLatency (double bpm, bool playing) override
    {
        const int f = (int) std::lround (fx->load());
        const int bars = (f == RevVerb) ? juce::jlimit (0, 2, (int) std::lround (fol->load())) : 0;
        if (bars == 0) { latS = 0; latBars = 0; return; }
        bpm = juce::jlimit (40.0, 300.0, bpm);
        // the look-ahead follows the tempo only when it is switched on or while the transport is stopped,
        // so tempo automation during playback never moves the latency under the host
        if (bars != latBars || (! playing && std::abs (bpm - latBpm) > 0.25))
        {
            latBars = bars; latBpm = bpm;
            latS = juce::jlimit (0, maxLat, (int) std::lround (bars * 4.0 * 60.0 / bpm * sampleRate));
        }
    }

    void reset() override
    {
        for (auto& c : ch) c.clear();
        rev.clear(); rev2.clear(); revBus.clear(); duckEnv = 0; busKey = -1;
        for (auto& v : rvBuf) std::fill (v.begin(), v.end(), 0.0f); rvW = 0; rvP = 0;
        for (auto& v : fDry) std::fill (v.begin(), v.end(), 0.0f); fW = 0; fConv.reset();
        for (auto& q : aaIn) q.reset(); for (auto& q : aaOut) q.reset(); apL.clear(); apR.clear();
        lfo = 0; lfo2 = 0; ctr = 0; lastFx = -1; rng = 0x1234567u; envD = 0; swellEnv = 0;
        for (auto& e : vocE) e = 0;
        for (auto& b : vocA) b.reset();
        for (auto& b : vocS) b.reset();
    }

    void process (juce::AudioBuffer<float>& buf) override
    {
        const int n = buf.getNumSamples(), nch = std::min (2, buf.getNumChannels());
        const int f = std::max (0, std::min ((int) kNumFx - 1, (int) std::lround (fx->load())));
        const float a = std::max (0.0f, std::min (1.0f, amt->load() * 0.01f));
        const float wet = std::max (0.0f, std::min (1.0f, mix->load() * 0.01f));
        const float og = std::pow (10.0f, out->load() / 20.0f);
        if (f == NoFx) { if (lastFx != NoFx) { reset(); lastFx = NoFx; } measureOutput (buf); return; }   // no effect selected: untouched
        if (f != lastFx) { reset(); lastFx = f; configure (f); }
        static const float makeupDb[kNumFx] { -8, 1, 1, -1.5f, 5.5f, 18, 8, 5, 8, -10, 6, -3.5f, 0, -3.5f, -5, 1.5f, 5, 9, -1, 0, 0 };
        const float mk = std::pow (10.0f, makeupDb[f] / 20.0f);
        beatNow = 60.0 / std::max (30.0, std::min (300.0, hostBpm)) * fs;
        configureAmount (f, a);
        if (f == RevVerb && latS > 0) { processFollow (buf, a, wet, og, mk); return; }

        float* L = buf.getWritePointer (0);
        float* R = nch > 1 ? buf.getWritePointer (1) : L;
        const double beat = 60.0 / std::max (30.0, std::min (300.0, hostBpm)) * fs;

        for (int i = 0; i < n; ++i)
        {
            const float xl = L[i], xr = R[i], xm = 0.5f * (xl + xr);
            float yl = 0, yr = 0;
            // dry envelope (for ducking / swells)
            const float ax = std::fabs (xm);
            envD += (ax > envD ? 0.02f : 0.0004f) * (ax - envD);

            switch (f)
            {
                case Demon: {
                    // stays on the same note: octave-down (+ two octaves down from half Amount) layers, never a detune
                    const float o1l = ch[0].ps.process (xl, 0.5f), o1r = ch[1].ps.process (xr, 0.5f);
                    const float o2l = subG > 0 ? ch[0].ps2.process (xl, 0.25f) : 0.0f, o2r = subG > 0 ? ch[1].ps2.process (xr, 0.25f) : 0.0f;
                    float l = o1l + subG * o2l, r = o1r + subG * o2r;
                    l = ch[0].lp.process (std::tanh (l * drive) / std::tanh (drive));
                    r = ch[1].lp.process (std::tanh (r * drive) / std::tanh (drive));
                    float rl, rr; rev.process (0.5f * (l + r) * 0.4f, rl, rr);
                    yl = (l + rl * revAmt) * demG; yr = (r + rr * revAmt) * demG; break; }
                case Chipmunk: {
                    const float l = ch[0].hp.process (ch[0].ps.process (xl, ratio));
                    const float r = ch[1].hp.process (ch[1].ps.process (xr, ratio * 1.004f));
                    yl = l; yr = r; break; }
                case Twinkle: {
                    const float s = ch[0].hp.process (ch[0].ps.process (xm, 2.0f) + 0.6f * ch[1].ps.process (xm, 4.0f));
                    float rl, rr; rev.process (s * 0.5f, rl, rr);
                    yl = rl * 1.4f; yr = rr * 1.4f; break; }
                case Voicemail: {
                    auto proc = [&] (Chan& c, float x) {
                        x = c.bp2.process (c.bp.process (x));
                        x = std::tanh (x * drive) / std::tanh (drive);
                        if (++c.hold >= holdN) { c.hold = 0; c.held = std::round (x * bitsQ) / bitsQ; }
                        return c.held + noise() * 0.004f * amtNow; };
                    yl = yr = proc (ch[0], xm); break; }
                case Robot: {
                    lfo += ringHz / fs; if (lfo >= 1) lfo -= 1;
                    const float car = std::sin (6.2831853f * lfo);
                    auto proc = [&] (Chan& c, float x) {
                        float y = x * car;
                        y = c.comb.process (y, combN, 0.55f);
                        return std::round (y * 64.0f) / 64.0f; };
                    yl = proc (ch[0], xl); yr = proc (ch[1], xr); break; }
                case Whisper: {
                    float s = 0;
                    for (int b = 0; b < kVoc; ++b)
                    {
                        const float e = std::fabs (vocA[b].process (xm));
                        vocE[b] += (e > vocE[b] ? 0.05f : 0.004f) * (e - vocE[b]);
                        s += vocS[b].process (noise()) * vocE[b] * vocW[b];
                    }
                    s = ch[0].hp.process (s) * 3.0f;
                    yl = yr = s; break; }
                case DelayBus: case SplitDelay: case CallResp: {
                    const float dmax = 4.4f * fs, dl = std::min (dmax, (float) (beat * dlyBeatsL)), dr = std::min (dmax, (float) (beat * dlyBeatsR));
                    const float duck = 1.0f - std::min (0.85f, envD * duckAmt);
                    float tl = ch[0].dl.read (dl), tr = ch[1].dl.read (dr);
                    float inL = ch[0].hp.process (ch[0].lp.process (pingPong ? xm : xl)), inR = ch[1].hp.process (ch[1].lp.process (pingPong ? 0.0f : xr));
                    if (pingPong) { ch[0].dl.write (inL + tr * fb); ch[1].dl.write (tl * fb); }
                    else          { ch[0].dl.write (inL + tl * fb); ch[1].dl.write (inR + tr * fb); }
                    yl = tl * duck; yr = tr * duck; break; }
                case ReverbBus: case Swells: {
                    const float pre = ch[0].dl.read ((float) preN);
                    ch[0].dl.write (ch[0].hp.process (xm));
                    float rl, rr; revBus.process (ch[0].lp.process (pre), rl, rr);
                    // ducker: fast attack, OPEN = how fast the reverb comes back once the voice stops
                    duckEnv += (ax > duckEnv ? dAtt : (f == Swells ? dFast : dRel)) * (ax - duckEnv);
                    float g = 1.0f;
                    if (f == ReverbBus) g = 1.0f - amtNow * std::min (1.0f, duckEnv * 10.0f);
                    else { const float target = 1.0f - std::min (1.0f, duckEnv * 18.0f); swellEnv += (target > swellEnv ? dRel : dAtt) * (target - swellEnv); g = swellEnv * 1.6f * (0.3f + 0.7f * amtNow); }
                    yl = rl * g * busG; yr = rr * g * busG; break; }
                case Crushed: {
                    auto proc = [&] (Chan& c, float x) {
                        x = std::tanh (x * drive) / std::tanh (drive);
                        if (++c.hold >= holdN) { c.hold = 0; c.held = std::round (x * bitsQ) / bitsQ; }
                        return c.lp.process (c.held); };
                    yl = proc (ch[0], xl); yr = proc (ch[1], xr); break; }
                case Flutter: {
                    lfo += flutHz / fs; if (lfo >= 1) { lfo -= 1; flutTarget = 0.3f + 0.7f * uni(); }
                    const float g = 1.0f - depth * (0.5f + 0.5f * std::sin (6.2831853f * lfo)) * flutTarget;
                    lfo2 += 0.7f / fs; if (lfo2 >= 1) lfo2 -= 1;
                    const float m = 0.0025f * fs * (1.0f + 0.4f * std::sin (6.2831853f * lfo2));
                    ch[0].dl.write (xl); ch[1].dl.write (xr);
                    yl = ch[0].lp.process (0.5f * (xl + ch[0].dl.read (m))) * g;
                    yr = ch[1].lp.process (0.5f * (xr + ch[1].dl.read (m * 1.13f))) * g; break; }
                case Flanger: {
                    lfo += 0.18f / fs; if (lfo >= 1) lfo -= 1;
                    const float s0 = 0.5f + 0.5f * std::sin (6.2831853f * lfo), s1 = 0.5f + 0.5f * std::cos (6.2831853f * lfo);
                    const float dmin = 0.0004f * fs, dmax = (0.0015f + 0.0045f * depth) * fs;
                    const float tl = ch[0].dl.read (dmin + (dmax - dmin) * s0), tr = ch[1].dl.read (dmin + (dmax - dmin) * s1);
                    ch[0].dl.write (xl + tl * fb); ch[1].dl.write (xr + tr * fb);
                    yl = 0.7f * (xl + tl); yr = 0.7f * (xr + tr); break; }
                case Repeater: {
                    const int period = (int) std::max (64.0, beat);          // one beat
                    const int slice  = std::max (32, (int) (beat / repDiv)); // captured slice
                    const int pos = (int) (ctr % period);
                    if (pos < slice) { ch[0].rep[pos] = xl; ch[1].rep[pos] = xr; yl = xl; yr = xr; }
                    else
                    {
                        const int k = (pos - slice) % slice;
                        const float w = std::min (1.0f, std::min (k, slice - k) / (0.002f * fs + 1.0f));
                        yl = ch[0].rep[k] * w; yr = ch[1].rep[k] * w;
                    }
                    ++ctr; break; }
                case Evolve: {
                    lfo += (float) (1.0 / (beat * 8.0)); if (lfo >= 1) lfo -= 1;      // 2 bars per sweep
                    const float sw = 0.5f - 0.5f * std::cos (6.2831853f * lfo);
                    const float fc = 250.0f * std::pow (7000.0f / 250.0f, sw);
                    if ((i & 15) == 0) { ch[0].sv.set (fs, fc, resQ); ch[1].sv.set (fs, fc * 1.06f, resQ); }
                    yl = ch[0].sv.process (xl); yr = ch[1].sv.process (xr); break; }
                case Game: {
                    auto proc = [&] (Chan& c, float x, float ratioUp) {
                        float s = c.ps.process (x, ratioUp);
                        s = (s > 0.0f ? 1.0f : -1.0f) * std::min (1.0f, std::fabs (s) * 6.0f) * 0.35f;
                        if (++c.hold >= holdN) { c.hold = 0; c.held = std::round ((x * 0.7f + s) * 16.0f) / 16.0f; }
                        const float d = c.dl.read ((float) (beat * 0.5));
                        c.dl.write (c.held + d * 0.35f);
                        return c.held + d * 0.5f; };
                    yl = proc (ch[0], xl, 2.0f); yr = proc (ch[1], xr, 2.0f); break; }
                case Creep: {
                    lfo += 0.35f / fs; if (lfo >= 1) lfo -= 1;
                    const float wob = std::pow (2.0f, (std::sin (6.2831853f * lfo) * 35.0f * amtNow) / 1200.0f);
                    float l = ch[0].ps.process (xl, ratio * wob), r = ch[1].ps.process (xr, ratio / wob);
                    l = ch[0].lp.process (l); r = ch[1].lp.process (r);
                    float rl, rr; rev.process (0.5f * (l + r) * 0.5f, rl, rr);
                    yl = l * 0.8f + rl * revAmt; yr = r * 0.8f + rr * revAmt; break; }
                case RevVerb: {
                    // reverse reverb: the tail of every phrase is recorded in beat-long segments and played backwards
                    // (two overlapping read heads with sin^2 windows), so the reverb swells up instead of decaying
                    float rl, rr; rev2.process (ch[0].hp.process (xm), rl, rr);
                    const int NB = (int) rvBuf[0].size();
                    rvBuf[0][(size_t) rvW] = rl; rvBuf[1][(size_t) rvW] = rr;
                    if (++rvW >= NB) rvW = 0;
                    const int Nc = std::max (64, std::min (NB / 2 - 4, rvLen));
                    float ol = 0, orr = 0;
                    for (int h = 0; h < 2; ++h)
                    {
                        int ph = (rvP + h * (Nc / 2)) % Nc;
                        if (ph == 0) rvStart[h] = rvW;
                        const float wgt = std::sin (3.14159265f * (float) ph / (float) Nc);
                        int ri = rvStart[h] - 1 - ph; while (ri < 0) ri += NB;
                        ol += rvBuf[0][(size_t) ri] * wgt * wgt; orr += rvBuf[1][(size_t) ri] * wgt * wgt;
                    }
                    if (++rvP >= Nc) rvP = 0;
                    yl = ch[0].lp.process (ol); yr = ch[1].lp.process (orr); break; }
                case Chop: {
                    // tempo-locked gate: the grid follows the song position, so the chops sit on the project's beat
                    static const double div[6] { 1.0, 0.5, 1.0 / 3.0, 0.25, 1.0 / 6.0, 0.125 };
                    const double d = div[std::max (0, std::min (5, (int) std::lround (chDiv->load())))];
                    const double ph = hostPpq + (double) i * hostBpm / (60.0 * fs);
                    double pos = std::fmod (ph / d, 1.0); if (pos < 0) pos += 1.0;
                    const float duty = 0.9f - 0.75f * amtNow;
                    const float gate = pos < duty ? 1.0f : 0.0f;
                    chopG += (gate > chopG ? chopAtt : chopRel) * (gate - chopG);
                    yl = xl * chopG; yr = xr * chopG; break; }
                default: yl = xl; yr = xr; break;
            }
            yl *= mk; yr *= mk;
            const float dryG = f == RevVerb ? 1.0f : 1.0f - wet;   // reverse reverb: dry stays, MIX = swell level
            L[i] = og * (xl * dryG + yl * wet);
            if (nch > 1) R[i] = og * (xr * dryG + yr * wet);
        }
        measureOutput (buf);
    }

private:
    // ---------- building blocks
    struct Biquad
    {
        float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
        void reset() { z1 = z2 = 0; }
        float process (float x) { const float y = b0 * x + z1; z1 = b1 * x - a1 * y + z2; z2 = b2 * x - a2 * y; return y; }
        void set (int type, float fs, float f, float q)
        {
            f = std::max (10.0f, std::min (0.45f * fs, f));
            const float w = 6.2831853f * f / fs, cs = std::cos (w), al = std::sin (w) / (2 * q);
            float B0, B1, B2, A0 = 1 + al, A1 = -2 * cs, A2 = 1 - al;
            if (type == 0) { B0 = (1 - cs) / 2; B1 = 1 - cs; B2 = (1 - cs) / 2; }          // LP
            else if (type == 1) { B0 = (1 + cs) / 2; B1 = -(1 + cs); B2 = (1 + cs) / 2; } // HP
            else { B0 = al; B1 = 0; B2 = -al; }                                         // BP (0 dB peak)
            b0 = B0 / A0; b1 = B1 / A0; b2 = B2 / A0; a1 = A1 / A0; a2 = A2 / A0;
        }
    };
    struct Svf   // resonant low-pass (TPT state variable)
    {
        float g = 0, k = 1, s1 = 0, s2 = 0;
        void set (float fs, float fc, float q) { g = std::tan (3.14159265f * std::min (0.45f * fs, fc) / fs); k = 1.0f / q; }
        float process (float x) { const float v1 = (s1 + g * (x - s2)) / (1 + g * (g + k)); const float v2 = s2 + g * v1; s1 = 2 * v1 - s1; s2 = 2 * v2 - s2; return v2; }
        void reset() { s1 = s2 = 0; }
    };
    struct Delay
    {
        std::vector<float> b; int w = 0;
        void prepare (int len) { b.assign ((size_t) len, 0.0f); w = 0; }
        void clear() { std::fill (b.begin(), b.end(), 0.0f); w = 0; }
        void write (float x) { b[(size_t) w] = x; if (++w >= (int) b.size()) w = 0; }
        float read (float d) const
        {
            const int N = (int) b.size(); d = std::max (1.0f, std::min ((float) N - 2, d));
            float r = (float) w - d; while (r < 0) r += (float) N;
            const int i0 = (int) r; const float fr = r - (float) i0; const int i1 = (i0 + 1) % N;
            return b[(size_t) i0] + fr * (b[(size_t) i1] - b[(size_t) i0]);
        }
    };
    struct Comb
    {
        std::vector<float> b; int w = 0;
        void prepare (int len) { b.assign ((size_t) len, 0.0f); w = 0; }
        void clear() { std::fill (b.begin(), b.end(), 0.0f); }
        float process (float x, int n, float g)
        {
            const int N = (int) b.size(); n = std::max (1, std::min (N - 1, n));
            const int r = (w - n + N) % N; const float y = x + g * b[(size_t) r];
            b[(size_t) w] = y; if (++w >= N) w = 0; return y * (1 - g);
        }
    };
    struct Shifter   // dual-tap granular pitch shifter
    {
        std::vector<float> b; int w = 0; float ph = 0, win = 2048;
        void prepare (float fs) { win = 0.045f * fs; b.assign ((size_t) (win * 2 + 16), 0.0f); w = 0; ph = 0; }
        void clear() { std::fill (b.begin(), b.end(), 0.0f); ph = 0; }
        float tap (float d) const
        {
            const int N = (int) b.size(); float r = (float) w - 1 - d; while (r < 0) r += (float) N;
            const int i0 = (int) r; const float fr = r - (float) i0;
            return b[(size_t) i0] + fr * (b[(size_t) ((i0 + 1) % N)] - b[(size_t) i0]);
        }
        float process (float x, float ratio)
        {
            b[(size_t) w] = x; if (++w >= (int) b.size()) w = 0;
            ph += (1.0f - ratio) / win; while (ph >= 1) ph -= 1; while (ph < 0) ph += 1;
            const float p2 = ph + 0.5f >= 1 ? ph - 0.5f : ph + 0.5f;
            const float g1 = std::sin (3.14159265f * ph), g2 = std::sin (3.14159265f * p2);
            return tap (ph * win) * g1 * g1 + tap (p2 * win) * g2 * g2;
        }
    };
    struct Fdn   // 8-line feedback delay network reverb
    {
        std::array<std::vector<float>, 8> d; std::array<int, 8> w {}, len {}; std::array<float, 8> g {}, lp {};
        float damp = 0.3f;
        void prepare (float fs)
        {
            static const float ms[8] { 29.7f, 37.1f, 41.1f, 43.7f, 47.9f, 53.3f, 59.3f, 67.1f };
            for (int k = 0; k < 8; ++k)
            {
                d[(size_t) k].assign ((size_t) (ms[k] * 0.001f * fs * 2.7f) + 2, 0.0f);
                len[(size_t) k] = (int) (ms[k] * 0.001f * fs * 1.6f); w[(size_t) k] = 0;
            }
            setRt (fs, 2.0f, 0.35f);
        }
        void clear() { for (auto& v : d) std::fill (v.begin(), v.end(), 0.0f); lp.fill (0); }
        /** Room size: scales all delay lines (0.4 .. 2.6). */
        void setSize (float fs, float scale)
        {
            static const float ms[8] { 29.7f, 37.1f, 41.1f, 43.7f, 47.9f, 53.3f, 59.3f, 67.1f };
            for (int k = 0; k < 8; ++k)
            {
                const auto K = (size_t) k;
                len[K] = std::max (8, std::min ((int) d[K].size() - 2, (int) (ms[k] * 0.001f * fs * scale)));
                if (w[K] > len[K]) w[K] = 0;
            }
        }
        void setRt (float fs, float rt, float dmp)
        {
            for (int k = 0; k < 8; ++k) g[(size_t) k] = std::pow (10.0f, -3.0f * (float) len[(size_t) k] / (fs * std::max (0.1f, rt)));
            damp = dmp;
        }
        void process (float x, float& l, float& r)
        {
            float o[8];
            for (int k = 0; k < 8; ++k) { const auto K = (size_t) k; o[k] = d[K][(size_t) w[K]]; lp[K] += (1 - damp) * (o[k] - lp[K]); o[k] = lp[K]; }
            // 8x8 Hadamard
            float h[8]; for (int k = 0; k < 8; ++k) h[k] = o[k];
            for (int s = 1; s < 8; s <<= 1) for (int k = 0; k < 8; k += 2 * s) for (int j = k; j < k + s; ++j) { const float a = h[j], b = h[j + s]; h[j] = a + b; h[j + s] = a - b; }
            for (int k = 0; k < 8; ++k)
            {
                const auto K = (size_t) k;
                d[K][(size_t) w[K]] = x + h[k] * 0.35355339f * g[K];
                if (++w[K] > len[K]) w[K] = 0;
            }
            l = (o[0] - o[2] + o[4] - o[6]) * 0.5f; r = (o[1] - o[3] + o[5] - o[7]) * 0.5f;
        }
    };
    struct Chan
    {
        Shifter ps, ps2; Biquad lp, hp, bp, bp2; Delay dl; Comb comb; Svf sv;
        std::vector<float> rep; int hold = 0; float held = 0;
        void prepare (float fs) { ps.prepare (fs); ps2.prepare (fs); dl.prepare ((int) (fs * 4.5f)); comb.prepare ((int) (fs * 0.05f)); rep.assign ((size_t) (fs * 2.1f), 0.0f); }
        void clear() { ps.clear(); ps2.clear(); dl.clear(); comb.clear(); lp.reset(); hp.reset(); bp.reset(); bp2.reset(); sv.reset(); std::fill (rep.begin(), rep.end(), 0.0f); hold = 0; held = 0; }
    };

    static constexpr int kVoc = 14;
    void setupVocoder()
    {
        for (int b = 0; b < kVoc; ++b)
        {
            const float fc = 180.0f * std::pow (9000.0f / 180.0f, (float) b / (kVoc - 1));
            vocA[(size_t) b].set (2, fs, fc, 4.0f); vocS[(size_t) b].set (2, fs, fc, 4.0f);
            vocW[(size_t) b] = 0.6f + 0.8f * (float) b / (kVoc - 1);
        }
    }

    float noise() { rng = rng * 1664525u + 1013904223u; return (float) ((int32_t) rng) * (1.0f / 2147483648.0f); }
    float uni() { return 0.5f + 0.5f * noise(); }

    void configure (int f)
    {
        for (auto& c : ch) { c.lp.reset(); c.hp.reset(); }
        switch (f)
        {
            case Demon:     for (auto& c : ch) c.lp.set (0, fs, 3200.0f, 0.7f); rev.setRt (fs, 1.6f, 0.6f); break;
            case Chipmunk:  for (auto& c : ch) c.hp.set (1, fs, 250.0f, 0.7f); break;
            case Twinkle:   ch[0].hp.set (1, fs, 900.0f, 0.7f); break;
            case Voicemail: for (auto& c : ch) { c.bp.set (1, fs, 450.0f, 0.8f); c.bp2.set (0, fs, 3000.0f, 0.9f); } break;
            case Whisper:   ch[0].hp.set (1, fs, 700.0f, 0.7f); break;
            case DelayBus:  for (auto& c : ch) { c.hp.set (1, fs, 350.0f, 0.7f); c.lp.set (0, fs, 5200.0f, 0.7f); } break;
            case SplitDelay:for (auto& c : ch) { c.hp.set (1, fs, 250.0f, 0.7f); c.lp.set (0, fs, 6500.0f, 0.7f); } break;
            case CallResp:  for (auto& c : ch) { c.hp.set (1, fs, 600.0f, 0.7f); c.lp.set (0, fs, 3200.0f, 0.7f); } break;
            case ReverbBus: case Swells: ch[0].hp.set (1, fs, 300.0f, 0.7f); ch[0].lp.set (0, fs, 9000.0f, 0.7f); break;
            case Crushed:   for (auto& c : ch) c.lp.set (0, fs, 9000.0f, 0.7f); break;
            case Flutter:   for (auto& c : ch) c.lp.set (0, fs, 2200.0f, 0.8f); break;
            case Creep:     for (auto& c : ch) c.lp.set (0, fs, 2600.0f, 0.7f); rev.setRt (fs, 2.6f, 0.55f); break;
            case RevVerb:   ch[0].hp.set (1, fs, 250.0f, 0.7f); for (auto& c : ch) c.lp.set (0, fs, 8000.0f, 0.7f); break;
            default: break;
        }
    }

    /** Follow Signal: true reverse reverb that ends exactly where the phrase starts. With a look-ahead of L samples
        (reported to the host as latency, so the DAW plays this track L samples early), the reversed reverb of the
        future input is a plain convolution with the reverb impulse response turned backwards over [0, L):
        wet(t) = sum h(tau) x(t - L + tau). The dry signal is delayed by L to stay in place.
        CPU: the convolution runs in mono at half (or quarter) rate and the impulse response is built on a background
        thread, so the audio thread never stalls. */
    void processFollow (juce::AudioBuffer<float>& buf, float a, float wet, float og, float mk)
    {
        const int n = buf.getNumSamples(), nch = std::min (2, buf.getNumChannels());
        if (irLat != latS || std::fabs (a - irAmt) > 0.02f) requestIR (a);
        float* L = buf.getWritePointer (0);
        float* R = nch > 1 ? buf.getWritePointer (1) : L;
        // 1) anti-alias + decimate
        float* dbuf = fBuf.getWritePointer (0);
        int nd = 0; const int cap = fBuf.getNumSamples();
        for (int i = 0; i < n; ++i)
        {
            float x = ch[0].hp.process (0.5f * (L[i] + R[i]));
            x = aaIn[1].process (aaIn[0].process (x));
            if ((dPh + i) % dec == 0 && nd < cap) dbuf[nd++] = x;
        }
        // 2) convolution at the low rate
        if (nd > 0 && irReady.load())
        {
            float* chans[1] { dbuf };
            juce::dsp::AudioBlock<float> blk (chans, 1, (size_t) nd);
            fConv.process (juce::dsp::ProcessContextReplacing<float> (blk));
        }
        else std::fill (dbuf, dbuf + nd, 0.0f);
        // 3) interpolate back, decorrelate L/R, mix with the delayed dry signal
        const int NB = (int) fDry[0].size();
        int k = 0;
        for (int i = 0; i < n; ++i)
        {
            float y = 0.0f;
            if ((dPh + i) % dec == 0 && k < nd) y = dbuf[k++] * (float) dec;
            y = aaOut[1].process (aaOut[0].process (y));
            const float yl = ch[0].lp.process (apL.process (y)) * mk * kFollowGain;
            const float yr = ch[1].lp.process (apR.process (y)) * mk * kFollowGain;
            fDry[0][(size_t) fW] = L[i]; fDry[1][(size_t) fW] = R[i];
            int r = fW - latS; if (r < 0) r += NB;
            const float dl = fDry[0][(size_t) r], dr = fDry[1][(size_t) r];
            if (++fW >= NB) fW = 0;
            L[i] = og * (dl + yl * wet);                 // dry stays at full level, MIX = swell level
            if (nch > 1) R[i] = og * (dr + yr * wet);
        }
        dPh = (dPh + n) % dec;
        measureOutput (buf);
    }

    void requestIR (float a)
    {
        irLat = latS; irAmt = a;
        wantLat.store (latS); wantAmt.store (a); wantIR.store (true);
        if (! irBusy.exchange (true))
            irPool.addJob ([this]
            {
                while (wantIR.exchange (false))
                    buildFollowIR (wantLat.load(), wantAmt.load());
                irBusy.store (false);
            });
    }

    /** Runs on the background thread. */
    void buildFollowIR (int lat, float a)
    {
        const float fsd = fs / (float) dec;
        const int Lr = std::max (32, lat / dec);
        // decay chosen so the swell fills the window: RT = 0.5 .. 1.3 x the look-ahead
        Fdn t; t.prepare (fsd); t.setRt (fsd, juce::jlimit (0.5f, 12.0f, (0.5f + 0.8f * a) * (float) Lr / fsd), 0.3f);
        juce::AudioBuffer<float> ir (1, Lr);
        const int gap = (int) (0.012f * fsd), fadeN = std::max (1, std::min (Lr / 4, (int) (0.08f * fsd)));
        double e = 0;
        for (int k = 0; k < Lr; ++k)
        {
            float l, r; t.process (k == 0 ? 1.0f : 0.0f, l, r);
            float g = k < gap ? 0.0f : 1.0f;                    // short gap: the swell stops just before the phrase
            if (k > Lr - fadeN) g *= (float) (Lr - k) / (float) fadeN;   // soft start of the swell
            const float v = (l + r) * 0.70710678f * g;
            ir.setSample (0, Lr - 1 - k, v);                    // reversed
            e += (double) v * v;
        }
        ir.applyGain ((float) (1.0 / std::sqrt (std::max (1e-12, e))));
        fConv.loadImpulseResponse (std::move (ir), (double) fsd, juce::dsp::Convolution::Stereo::no,
                                   juce::dsp::Convolution::Trim::no, juce::dsp::Convolution::Normalise::no);
        irReady.store (true);
    }

    struct Ap   // short allpass for the L/R decorrelation of the mono swell
    {
        std::vector<float> b; int w = 0; float g = 0.6f;
        void init (int n) { b.assign ((size_t) std::max (2, n), 0.0f); w = 0; }
        void clear() { std::fill (b.begin(), b.end(), 0.0f); }
        float process (float x) { const float d = b[(size_t) w]; const float v = x + g * d; b[(size_t) w] = v; if (++w >= (int) b.size()) w = 0; return d - g * v; }
    };

    /** Note list shared with the GUI (HDN): 1/64T .. 1/2D, 1 BAR, 2 BARS -> length in quarter notes. */
    static float noteBeats (int i)
    {
        i = std::max (0, std::min (19, i));
        if (i == 18) return 4.0f; if (i == 19) return 8.0f;
        const float base = 4.0f * std::pow (2.0f, (float) (i / 3)) / 64.0f;
        return base * (i % 3 == 0 ? 2.0f / 3.0f : i % 3 == 2 ? 1.5f : 1.0f);
    }
    std::atomic<float>* fol = nullptr;
    std::atomic<float> *sdSync {}, *sdNl {}, *sdNr {}, *sdMl {}, *sdMr {}, *sdFb {}, *chDiv {};
    float chopG = 1.0f, chopAtt = 0.2f, chopRel = 0.2f;
    juce::dsp::Convolution fConv;
    juce::AudioBuffer<float> fBuf;
    std::array<std::vector<float>, 2> fDry; int fW = 0;
    int maxLat = 0, latS = 0, latBars = 0, irLat = -1, dec = 2, dPh = 0; double latBpm = 0; float irAmt = -1.0f;
    std::array<Biquad, 2> aaIn, aaOut; Ap apL, apR;
    std::atomic<bool> irBusy { false }, wantIR { false }, irReady { false };
    std::atomic<int> wantLat { 0 }; std::atomic<float> wantAmt { 0.5f };
    juce::ThreadPool irPool { 1 };   // declared last: destroyed (and joined) before everything it uses
    static constexpr float kFollowGain = 0.7f;

    void configureAmount (int f, float a)
    {
        amtNow = a;
        switch (f)
        {
            case Demon:
                subG = std::max (0.0f, (a - 0.35f) / 0.65f) * 0.9f; demG = std::pow (10.0f, (6.0f - 16.4f * a + 6.4f * a * a) / 20.0f); drive = 1.0f + 4.0f * a; revAmt = 0.15f + 0.5f * a;
                if (std::fabs (a - lastA) > 0.01f) { for (auto& c : ch) c.lp.set (0, fs, 4800.0f - 2800.0f * a, 0.7f); lastA = a; }
                break;
            case Chipmunk:  ratio = std::pow (2.0f, (5.0f + 7.0f * a) / 12.0f); break;
            case Twinkle:   if (std::fabs (a - lastA) > 0.01f) { rev.setRt (fs, 2.0f + 6.0f * a, 0.15f); lastA = a; } break;
            case Voicemail: drive = 1.5f + 5.0f * a; bitsQ = std::pow (2.0f, 11.0f - 6.0f * a); holdN = 1 + (int) (fs / (12000.0f - 7000.0f * a)); break;
            case Robot:     ringHz = 40.0f + 260.0f * a; combN = (int) (fs / (90.0f + 120.0f * a)); break;
            case DelayBus:  fb = 0.3f + 0.45f * a; dlyBeatsL = dlyBeatsR = 0.75f; pingPong = true; duckAmt = 6.0f; break;
            case SplitDelay:
                fb = std::max (0.0f, std::min (0.95f, sdFb->load() * 0.01f)); pingPong = false; duckAmt = 8.0f * a;   // AMOUNT = ducking
                if (sdSync->load() > 0.5f) { dlyBeatsL = noteBeats ((int) std::lround (sdNl->load())); dlyBeatsR = noteBeats ((int) std::lround (sdNr->load())); }
                else { const double bms = 60000.0 / std::max (30.0, std::min (300.0, hostBpm)); dlyBeatsL = (float) (sdMl->load() / bms); dlyBeatsR = (float) (sdMr->load() / bms); }
                break;
            case CallResp:  fb = 0.15f * a; dlyBeatsL = dlyBeatsR = 4.0f; pingPong = false; duckAmt = 0.0f; break;
            case ReverbBus: case Swells:
            {
                // TYPE: size, damping and colour of the bus reverb; TIME: decay; OPEN: release of the ducker; PRE: pre-delay
                struct Ty { float size, damp, hp, lp, gain; };
                static const Ty T[4] { { 0.9f, 0.12f, 250, 11000, 1.0f }, { 2.4f, 0.32f, 200, 8000, 0.8f },
                                       { 1.4f, 0.45f, 300, 6500, 1.0f }, { 0.55f, 0.40f, 200, 9000, 1.25f } };
                const int ti = std::max (0, std::min (3, (int) std::lround (rbType->load())));
                const float rt = std::max (0.2f, std::min (15.0f, rbTime->load()));
                const int key = ti * 100000 + (int) (rt * 100.0f);
                if (key != busKey)
                {
                    busKey = key; const auto& t = T[ti];
                    revBus.setSize (fs, t.size); revBus.setRt (fs, rt, t.damp);
                    ch[0].hp.set (1, fs, t.hp, 0.7f); ch[0].lp.set (0, fs, t.lp, 0.7f);
                    busG = t.gain * std::pow (10.0f, (2.0f - std::min (6.0f, rt)) * 0.6f / 20.0f);
                }
                const float open = std::max (5.0f, std::min (3000.0f, rbOpen->load()));
                dAtt = 1.0f - std::exp (-1.0f / (0.004f * fs)); dFast = 1.0f - std::exp (-1.0f / (0.03f * fs));
                dRel = 1.0f - std::exp (-1.0f / (open * 0.001f * fs));
                preN = std::max (1, (int) (std::max (0.0f, std::min (250.0f, rbPre->load())) * 0.001f * fs));
                break;
            }
            case Crushed:   drive = 1.0f + 6.0f * a; bitsQ = std::pow (2.0f, 12.0f - 8.5f * a); holdN = 1 + (int) (a * a * 14.0f); break;
            case Flutter:   flutHz = 5.0f + 9.0f * a; depth = 0.3f + 0.6f * a; break;
            case Flanger:   fb = 0.35f + 0.55f * a; depth = 0.4f + 0.6f * a; break;
            case Repeater:  repDiv = a < 0.34f ? 2.0f : a < 0.67f ? 4.0f : 8.0f; break;
            case Evolve:    resQ = 0.8f + 7.0f * a; break;
            case Game:      holdN = 2 + (int) (a * 6.0f); break;
            case RevVerb:
                if (std::fabs (a - lastA) > 0.01f) { rev2.setRt (fs, 1.5f + 4.0f * a, 0.3f); lastA = a; }
                rvLen = (int) std::min ((double) fs * 3.0, beatNow * (a < 0.5f ? 1.0 : 2.0)); break;
            case Creep:     ratio = std::pow (2.0f, -(2.0f + 5.0f * a) / 12.0f); revAmt = 0.3f + 0.6f * a; break;
            default: break;
        }
    }

    std::atomic<float> *fx {}, *amt {}, *mix {}, *out {};
    float fs = 48000.0f;
    std::array<Chan, 2> ch;
    Fdn rev, rev2, revBus;
    float duckEnv = 0, dFast = 0.001f, dAtt = 0.01f, dRel = 0.001f, busG = 1; int busKey = -1;
    std::atomic<float> *rbType {}, *rbTime {}, *rbOpen {}, *rbPre {};
    std::array<Biquad, kVoc> vocA, vocS; std::array<float, kVoc> vocE {}, vocW {};
    float lfo = 0, lfo2 = 0, flutTarget = 1, envD = 0, swellEnv = 0, lastA = -1;
    long long ctr = 0; int lastFx = -1; uint32_t rng = 0x1234567u;
    float ratio = 1, drive = 1, revAmt = 0.3f, bitsQ = 256, ringHz = 100, fb = 0.4f, dlyBeatsL = 0.75f, dlyBeatsR = 0.75f,
          duckAmt = 0, subG = 0, demG = 1, flutHz = 8, depth = 0.5f, repDiv = 4, resQ = 2, amtNow = 0.5f;
    std::array<std::vector<float>, 2> rvBuf; int rvW = 0, rvP = 0, rvLen = 24000; int rvStart[2] {}; double beatNow = 24000;
    int holdN = 1, combN = 400, preN = 2000; bool pingPong = true;
};
} // namespace sm
