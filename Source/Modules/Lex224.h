#pragma once
#include "M7Reverb.h"
#include "ModuleBase.h"
#include <juce_dsp/juce_dsp.h>
#include "EqModule.h"     // MatchedBiquad
#include "LexData.h"
#include "BinaryData.h"

namespace sm
{
/** 224-style digital reverb, fitted to the UADx Lexicon 224.

    Early part (first 170 ms of each program, deterministic in the original) is the measured response,
    convolved; Depth reshapes it (near <-> far) exactly as measured. The late field is a modulated
    8-line feedback delay network (with in-loop diffusers) with the 224's controls inside the loop (Bass / Mid decay with a
    crossover, Treble Decay low-pass), calibrated per program so that the octave-band decay times,
    the energy envelope and the tail spectrum match, then band-limited at 9.6 kHz like the converters. */
class Lex224 : public Module
{
public:
    explicit Lex224 (juce::AudioProcessorValueTreeState& s) : Module (s, "reverb")
    {
        prog = p ("prog"); bass = p ("bass"); mid = p ("mid"); xover = p ("xover"); treble = p ("treble");
        depth = p ("depth"); diff = p ("diff"); pre = p ("pre"); mix = p ("mix"); abbey = p ("abbey"); abHp = p ("abhp"); abLp = p ("ablp"); dcy = p ("dcy"); eng = p ("m7");
    }

    void prepare (double sr, int maxBlock, int numCh) override
    {
        Module::prepare (sr, maxBlock, numCh);
        conv.prepare ({ sr, (juce::uint32) juce::jmax (1, maxBlock), 2 });
        early.setSize (2, juce::jmax (1, maxBlock));
        preLen = (int) std::ceil (0.3 * sr) + 4;
        for (auto& d : preBuf) d.assign ((size_t) preLen, 0.0f);
        lateLen = (int) std::ceil (0.2 * sr) + 4;
        lateIn.assign ((size_t) lateLen, 0.0f);
        const double sc = sr / 48000.0;
        maxLine = (int) std::ceil (0.12 * sr) + 64;
        for (auto& l : line) l.assign ((size_t) maxLine, 0.0f);
        static const double apMs[4] { 4.771, 3.595, 12.73, 9.307 };
        static const double lapMs[8] { 7.31, 9.77, 11.39, 13.67, 8.53, 10.91, 12.29, 14.83 };   // in-loop diffusers (densify the tail)
        for (int k = 0; k < 8; ++k) { lapLen[k] = juce::jmax (1, (int) (lapMs[k] * 1.0e-3 * sr)); lap[k].assign ((size_t) lapLen[k] + 2, 0.0f); }
        for (int k = 0; k < 4; ++k) { apLen[k] = juce::jmax (1, (int) (apMs[k] * 1.0e-3 * sr)); ap[k].assign ((size_t) apLen[k], 0.0f); }
        int bi = 0; double best = 1e9;
        for (int k = 0; k < 6; ++k) if (std::abs (lexBLRates[k] - sr) < best) { best = std::abs (lexBLRates[k] - sr); bi = k; }
        blIdx = bi; blOK = best < 1.0;
        juce::ignoreUnused (sc);
        m7.prepare (sr); m7L.assign ((size_t) juce::jmax (1, maxBlock), 0.0f); m7R = m7L;
        progKey = -1; depthKey = -1000;
        reset();
    }

    void reset() override
    {
        conv.reset(); m7.reset();
        for (auto& d : preBuf) std::fill (d.begin(), d.end(), 0.0f);
        std::fill (lateIn.begin(), lateIn.end(), 0.0f);
        for (auto& l : line) std::fill (l.begin(), l.end(), 0.0f);
        for (auto& a : ap) std::fill (a.begin(), a.end(), 0.0f);
        for (auto& a : lap) std::fill (a.begin(), a.end(), 0.0f); for (auto& w : law) w = 0;
        for (int i = 0; i < 8; ++i) { lpx[i] = lpt[i] = 0.0f; cur[i] = tgt[i] = 0.0f; ph[i] = 0.0; }
        for (auto& f : eq) f.reset();
        for (auto& f : bl) f.reset();
        for (auto& f : abbF) f.reset();
        wpre = wlate = 0; for (auto& w : lw) w = 0; for (auto& w : aw) w = 0;
    }

    /** M7-style engine (see M7Reverb.h). The 224 controls are mapped onto the M7 parameter set:
        TIME x MID = Reverb Time, BASS/MID = LF RT multiply (crossover = CROSSOVER), TREBLE = Roll Off,
        DIFFUSION = Diffusion + Density, DEPTH = Early/Reverb balance, PREDELAY = Pre Delay; the program picks Size,
        Early Select, HF RT multiply and Modulation. */
    void processM7 (juce::AudioBuffer<float>& buffer, int pi)
    {
        struct Map { float size; int er; float hfm, mod, erRoll; };
        static const Map MP[9] { { 55, 6, 0.55f, 30, 7000 }, { 34, 1, 0.75f, 20, 9000 }, { 88, 12, 0.5f, 35, 6000 },
                                 { 45, 4, 0.6f, 15, 6500 }, { 28, 0, 0.8f, 15, 11000 }, { 50, 7, 0.6f, 30, 9000 },
                                 { 18, 2, 0.6f, 10, 8000 }, { 38, 1, 0.7f, 25, 9000 }, { 60, 8, 0.55f, 85, 7000 } };
        const auto& m = MP[pi];
        sm::M7Engine::Params P;
        const float dScale = dcy != nullptr ? juce::jlimit (0.25f, 4.0f, dcy->load()) : 1.0f;
        P.rt = juce::jlimit (0.2f, 30.0f, mid->load() * dScale);
        P.lfm = juce::jlimit (0.2f, 4.0f, bass->load() / juce::jmax (0.1f, mid->load()));
        P.lfx = juce::jlimit (80.0f, 4800.0f, xover->load());
        P.roll = juce::jlimit (500.0f, 20000.0f, treble->load() * 1.6f);
        P.hfm = m.hfm; P.hfx = 4500; P.size = m.size; P.erSel = m.er; P.mod = m.mod; P.erRoll = m.erRoll;
        const float d = juce::jlimit (1.0f, 63.0f, diff->load());
        P.diff = 30.0f + d; P.dens = 35.0f + d;
        P.bal = (depth->load() - 23.0f) * 0.25f;   // >0 favours the late tail
        P.pre = juce::jlimit (0.0f, 250.0f, pre->load());
        P.vlfCut = false;

        const int n = buffer.getNumSamples(), nch = juce::jmin (2, buffer.getNumChannels());
        if ((int) m7L.size() < n) { m7L.resize ((size_t) n); m7R.resize ((size_t) n); }
        float* outL = buffer.getWritePointer (0);
        float* outR = nch > 1 ? buffer.getWritePointer (1) : outL;
        const bool abb = abbey->load() > 0.5f;
        const float hpF = juce::jlimit (20.0f, 4000.0f, abHp->load()), lpF = juce::jlimit (1000.0f, 20000.0f, abLp->load());
        if (abb && (! abbOn || hpF != abbHpF || lpF != abbLpF)) { setAbbey (hpF, lpF, ! abbOn); abbHpF = hpF; abbLpF = lpF; }
        abbOn = abb;
        for (int i = 0; i < n; ++i)
        {
            float xl = outL[i], xr = outR[i];
            if (abb) { xl = abbF[1].process (abbF[0].process (xl, 0), 0); xr = abbF[1].process (abbF[0].process (xr, 1), 1); }
            m7L[(size_t) i] = xl; m7R[(size_t) i] = xr;
        }
        m7.process (m7L.data(), m7R.data(), n, P);
        const float wet = juce::jlimit (0.0f, 1.0f, mix->load() * 0.01f);
        for (int i = 0; i < n; ++i)
        {
            const float wl = m7L[(size_t) i] * kM7Gain, wr = m7R[(size_t) i] * kM7Gain;
            const float dl = outL[i], dr = outR[i];
            outL[i] = dl + (wl - dl) * wet;
            if (nch > 1) outR[i] = dr + (wr - dr) * wet;
        }
        measureOutput (buffer);
    }

    sm::M7Engine m7; std::vector<float> m7L, m7R; bool m7On = false; std::atomic<float>* eng = nullptr;
    static constexpr float kM7Gain = 1.4f;

    void process (juce::AudioBuffer<float>& buffer) override
    {
        const int pi = juce::jlimit (0, 8, (int) std::lround (prog->load()));
        const bool useM7 = eng != nullptr && eng->load() > 0.5f;
        if (useM7 != m7On) { m7On = useM7; if (useM7) m7.reset(); else reset(); }
        if (useM7) { processM7 (buffer, pi); return; }
        const auto& P = lexProgs[pi];
        const float dep = juce::jlimit (0.0f, 71.0f, depth->load());
        const int dk = (int) std::lround (dep);
        if (pi != progKey || dk != depthKey) { loadEarly (pi, dep); progKey = pi; depthKey = dk; configureEq (pi); }

        const double fs = sampleRate;
        // late field parameters
        // DECAY: master length (x0.25 .. x4) on both decay times; the GUI shows the resulting mid decay in seconds
        const float dScale = dcy != nullptr ? juce::jlimit (0.25f, 4.0f, dcy->load()) : 1.0f;
        const float tB = juce::jlimit (0.1f, 60.0f, bass->load() * dScale), tM = juce::jlimit (0.1f, 60.0f, mid->load() * dScale);
        const double Tl = P.ml * lexQ[0] * std::pow (tB, lexQ[1]);
        const double Tm = P.mm * lexQ[2] * std::pow (tM, lexQ[3]);
        const double fx = juce::jmin (0.45 * fs, (double) lexQ[4] * xover->load());
        const double ft = juce::jmin (0.45 * fs, (double) lexQ[5] * P.kt * treble->load());
        static const double D[8] { 37.1, 41.3, 47.9, 53.7, 61.1, 67.3, 73.9, 83.3 };
        float gl[8], gm[8]; int L[8];
        for (int i = 0; i < 8; ++i)
        {
            L[i] = juce::jlimit (8, maxLine - 40, (int) (D[i] * lexQ[6] * P.ds * 1.0e-3 * fs * kLen));
            const double Le = L[i] + (lapG > 0.0f ? lapLen[i] : 0);       // loop length incl. the in-loop diffuser
            gl[i] = (float) std::pow (10.0, -3.0 * Le / (Tl * fs));
            gm[i] = (float) std::pow (10.0, -3.0 * Le / (Tm * fs));
        }
        const float cx = (float) (1.0 - std::exp (-2.0 * juce::MathConstants<double>::pi * fx / fs));
        const float ct = (float) (1.0 - std::exp (-2.0 * juce::MathConstants<double>::pi * ft / fs));
        const float alpha = lexQ[7];
        const float d = juce::jlimit (1.0f, 63.0f, diff->load());
        const float g = juce::jmin (0.78f, 0.6f * std::pow (d / 28.0f, 0.6f));
        const float md = (float) (modMs * 1.0e-3 * fs), mr = (float) (1.0 / fs), smooth = (float) (0.0005 * 48000.0 / fs);

        const double depthLate = juce::Decibels::decibelsToGain (dep <= 23.0f ? -1.3f * (23.0f - dep) / 23.0f : 4.7f * (dep - 23.0f) / 48.0f);
        const float lateG = (float) (P.G * depthLate) * eqGain * 1.07f;   // +0.6 dB: level of the denser tail

        const int preS = juce::jlimit (0, preLen - 2, (int) std::lround (juce::jmax (0.0f, pre->load() - P.basePre) * 1.0e-3 * fs));
        const int dlS = juce::jlimit (1, lateLen - 2, (int) std::lround (P.Dl * fs));
        const bool abb = abbey->load() > 0.5f;
        const float hpF = juce::jlimit (20.0f, 4000.0f, abHp->load()), lpF = juce::jlimit (1000.0f, 20000.0f, abLp->load());
        if (abb && (! abbOn || hpF != abbHpF || lpF != abbLpF)) { setAbbey (hpF, lpF, ! abbOn); abbHpF = hpF; abbLpF = lpF; }
        abbOn = abb;
        const float wet = juce::jlimit (0.0f, 1.0f, mix->load() * 0.01f);

        const int n = buffer.getNumSamples(), nch = juce::jmin (2, buffer.getNumChannels());
        if (early.getNumSamples() < n) early.setSize (2, n, false, false, true);
        float* outL = buffer.getWritePointer (0);
        float* outR = nch > 1 ? buffer.getWritePointer (1) : outL;
        float* eL = early.getWritePointer (0);
        float* eR = early.getWritePointer (1);
        std::vector<float>& lateOut = scratch; if ((int) lateOut.size() < 2 * n) lateOut.resize ((size_t) (2 * n));

        static const float sl[8] { 1, -1, 1, -1, 1, -1, 1, -1 }, srr[8] { 1, 1, -1, -1, 1, 1, -1, -1 };
        for (int i = 0; i < n; ++i)
        {
            float xl = outL[i], xr = outR[i];
            if (abb) { xl = abbF[1].process (abbF[0].process (xl, 0), 0); xr = abbF[1].process (abbF[0].process (xr, 1), 1); }
            // pre-delay
            preBuf[0][(size_t) wpre] = xl; preBuf[1][(size_t) wpre] = xr;
            int rp = wpre - preS; if (rp < 0) rp += preLen;
            const float pl = preBuf[0][(size_t) rp], pr = preBuf[1][(size_t) rp];
            wpre = (wpre + 1) % preLen;
            eL[i] = pl; eR[i] = pr;

            // late field: mono input, its own onset delay
            lateIn[(size_t) wlate] = 0.5f * (pl + pr);
            int lr = wlate - dlS; if (lr < 0) lr += lateLen;
            float u = lateIn[(size_t) lr];
            wlate = (wlate + 1) % lateLen;
            for (int k = 0; k < 4; ++k)
            {
                auto& a = ap[k]; const float dd = a[(size_t) aw[k]]; const float v = u + g * dd;
                a[(size_t) aw[k]] = v; u = dd - g * v; aw[k] = (aw[k] + 1) % apLen[k];
            }
            float o[8], s = 0.0f;
            for (int k = 0; k < 8; ++k)
            {
                ph[k] += mr * (1.0f + 0.13f * k);
                if (ph[k] >= 1.0) { ph[k] -= 1.0; tgt[k] = rnd(); }
                cur[k] += smooth * (tgt[k] - cur[k]);
                const float dl = (float) L[k] + md * cur[k];
                float r = (float) lw[k] - dl; while (r < 0.0f) r += (float) maxLine;
                const int i0 = (int) r; const float fr = r - (float) i0;
                const auto& b = line[k];
                const float a0 = b[(size_t) (i0 % maxLine)], a1 = b[(size_t) ((i0 + 1) % maxLine)];
                float y = a0 + (a1 - a0) * fr;
                if (lapG > 0.0f)
                {   // in-loop allpass diffuser
                    auto& a = lap[k]; const float dd = a[(size_t) law[k]]; const float v = y + lapG * dd;
                    a[(size_t) law[k]] = v; y = dd - lapG * v; law[k] = (law[k] + 1) % lapLen[k];
                }
                lpx[k] += cx * (y - lpx[k]);
                const float z = gl[k] * lpx[k] + gm[k] * (y - lpx[k]);
                lpt[k] += ct * (z - lpt[k]);
                o[k] = lpt[k] + alpha * (z - lpt[k]);
                s += o[k];
            }
            s *= 0.25f;
            float mxo[8];
            if (hadamard)
            {   // 8x8 Hadamard / sqrt(8): every line feeds every other line with equal weight
                float a[8]; for (int k = 0; k < 8; ++k) a[k] = o[k];
                for (int h = 1; h < 8; h <<= 1)
                    for (int k = 0; k < 8; k += 2 * h)
                        for (int j = k; j < k + h; ++j) { const float x0 = a[j], x1 = a[j + h]; a[j] = x0 + x1; a[j + h] = x0 - x1; }
                for (int k = 0; k < 8; ++k) mxo[k] = a[k] * 0.35355339f;
            }
            else for (int k = 0; k < 8; ++k) mxo[k] = o[k] - s;
            float ol = 0.0f, orr = 0.0f;
            for (int k = 0; k < 8; ++k)
            {
                line[k][(size_t) lw[k]] = mxo[k] + ((k & 1) == 0 ? 0.5f * u : -0.5f * u);
                lw[k] = (lw[k] + 1) % maxLine;
                ol += sl[k] * o[k]; orr += srr[k] * o[k];
            }
            ol *= 0.35f; orr *= 0.35f;
            // tail colour + 9.6 kHz converter band-limit
            for (int k = 0; k < nEq; ++k) { ol = eq[k].process (ol, 0); orr = eq[k].process (orr, 1); }
            ol = band (ol, 0); orr = band (orr, 1);
            lateOut[(size_t) (2 * i)] = ol * lateG; lateOut[(size_t) (2 * i + 1)] = orr * lateG;
        }

        // early part: convolution with the measured program onset
        juce::dsp::AudioBlock<float> blk (early.getArrayOfWritePointers(), 2, (size_t) n);
        conv.process (juce::dsp::ProcessContextReplacing<float> (blk));

        for (int i = 0; i < n; ++i)
        {
            const float wl = eL[i] + lateOut[(size_t) (2 * i)], wr = eR[i] + lateOut[(size_t) (2 * i + 1)];
            const float dl = outL[i], dr = outR[i];
            outL[i] = dl + (wl - dl) * wet;
            if (nch > 1) outR[i] = dr + (wr - dr) * wet;
        }
        measureOutput (buffer);
    }

private:
    std::atomic<float> *prog, *bass, *mid, *xover, *treble, *depth, *diff, *pre, *mix, *abbey, *abHp {}, *abLp {}, *dcy {};

    juce::dsp::Convolution conv;
    juce::AudioBuffer<float> early;
    std::vector<float> scratch;
    int progKey = -1, depthKey = -1000;

    std::vector<float> preBuf[2]; int preLen = 0, wpre = 0;
    std::vector<float> lateIn; int lateLen = 0, wlate = 0;
    std::vector<float> line[8]; int maxLine = 0, lw[8] {};
    std::vector<float> ap[4]; int apLen[4] {}, aw[4] {};
    std::vector<float> lap[8]; int lapLen[8] {}, law[8] {};
    // tail density: in-loop allpass diffusers + 0.8 ms random delay modulation (spectral roughness of the tail now
    // matches the 224: 6.4 dB vs 6.5 dB; before 8.9 dB = audible 'springy' resonances)
    float lapG = 0.4f, modMs = 0.8f, kLen = 1.0f; bool hadamard = false;
    float lpx[8] {}, lpt[8] {}, cur[8] {}, tgt[8] {};
    double ph[8] {};
    unsigned seed = 0x224u;
    float rnd() { seed = seed * 1664525u + 1013904223u; return (float) ((seed >> 8) & 0xffff) / 32768.0f - 1.0f; }

    MatchedBiquad eq[4]; int nEq = 0; float eqGain = 1.0f;
    MatchedBiquad abbF[2]; bool abbOn = false; float abbHpF = -1.0f, abbLpF = -1.0f;
    int blIdx = 1; bool blOK = true;
    MatchedBiquad bl[4];

    float band (float x, int c)
    {
        for (int k = 0; k < 4; ++k) x = bl[k].process (x, c);
        return x;
    }

    void loadEarly (int pi, float dep)
    {
        const int Ne = lexEarlyLen;
        const float* src = reinterpret_cast<const float*> (BinaryData::lex224_early_bin) + (size_t) pi * 2 * (size_t) Ne;
        juce::AudioBuffer<float> ir (2, Ne);
        for (int c = 0; c < 2; ++c)
        {
            float* d = ir.getWritePointer (c);
            for (int i = 0; i < Ne; ++i)
            {
                const float t = (float) i / 480.0f;                       // 10 ms steps
                const int k = juce::jlimit (0, 16, (int) t); const float f = juce::jlimit (0.0f, 1.0f, t - (float) k);
                const float c0 = lexDepth0[k] + (lexDepth0[k + 1] - lexDepth0[k]) * f;
                const float c7 = lexDepth71[k] + (lexDepth71[k + 1] - lexDepth71[k]) * f;
                const float db = dep <= 23.0f ? c0 * (23.0f - dep) / 23.0f : c7 * (dep - 23.0f) / 48.0f;
                d[i] = src[(size_t) c * (size_t) Ne + (size_t) i] * juce::Decibels::decibelsToGain (db);
            }
        }
        conv.loadImpulseResponse (std::move (ir), 48000.0, juce::dsp::Convolution::Stereo::yes,
                                  juce::dsp::Convolution::Trim::no, juce::dsp::Convolution::Normalise::no);
    }

    void configureEq (int pi)
    {
        const auto& P = lexProgs[pi];
        nEq = 0;
        for (int k = 0; k < 4; ++k)
        {
            const auto& s = P.eq[k];
            const double A = std::pow (10.0, s.g / 40.0), sA = std::sqrt (A), q = s.q;
            double num[3], den[3];
            if (s.kind == 0)      { num[0] = 1; num[1] = A / q; num[2] = 1; den[0] = 1; den[1] = 1 / (A * q); den[2] = 1; }
            else if (s.kind == 1) { num[0] = A; num[1] = A * sA / q; num[2] = A * A; den[0] = A; den[1] = sA / q; den[2] = 1; }
            else                  { num[0] = A * A; num[1] = A * sA / q; num[2] = A; den[0] = 1; den[1] = sA / q; den[2] = A; }
            eq[nEq].design (num, den, s.fc, sampleRate); eq[nEq].reset(); ++nEq;
        }
        eqGain = juce::Decibels::decibelsToGain (P.eqGain);
        for (int k = 0; k < 4; ++k)
        {
            auto& f = bl[k];
            if (blOK) { const float* c = lexBL[blIdx][k]; f.b0 = c[0]; f.b1 = c[1]; f.b2 = c[2]; f.a1 = c[3]; f.a2 = c[4]; }
            else
            {   // other rates: 8th-order Butterworth at 9.6 kHz
                static const double qs[4] { 0.5098, 0.6013, 0.9000, 2.5629 };
                const double w = 2.0 * juce::MathConstants<double>::pi * 9600.0 / sampleRate, cs = std::cos (w), al = std::sin (w) / (2.0 * qs[k]);
                const double a0 = 1 + al;
                f.b0 = (1 - cs) / 2 / a0; f.b1 = (1 - cs) / a0; f.b2 = f.b0; f.a1 = -2 * cs / a0; f.a2 = (1 - al) / a0;
            }
            f.reset();
        }
    }

    /** Abbey Road Mood: the EMI trick of filtering the reverb send - 2nd-order Butterworth high-pass + low-pass
        (12 dB/oct each, -3 dB at the set frequencies; defaults 600 Hz / 10 kHz). */
    void setAbbey (double hpHz, double lpHz, bool resetState)
    {
        const double fs = sampleRate;
        auto rbj = [fs, resetState] (MatchedBiquad& f, bool hp, double fc)
        {
            fc = juce::jmin (fc, 0.45 * fs);
            const double w = 2.0 * juce::MathConstants<double>::pi * fc / fs, cs = std::cos (w), al = std::sin (w) / (2.0 * 0.7071), a0 = 1 + al;
            if (hp) { f.b0 = (1 + cs) / 2 / a0; f.b1 = -(1 + cs) / a0; f.b2 = f.b0; }
            else    { f.b0 = (1 - cs) / 2 / a0; f.b1 = (1 - cs) / a0;  f.b2 = f.b0; }
            f.a1 = -2 * cs / a0; f.a2 = (1 - al) / a0; if (resetState) f.reset();
        };
        rbj (abbF[0], true, hpHz); rbj (abbF[1], false, lpHz);
    }
};
} // namespace sm
