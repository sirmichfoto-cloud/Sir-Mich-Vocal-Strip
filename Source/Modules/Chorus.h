#pragma once
#include "ModuleBase.h"
#include "EqModule.h"     // MatchedBiquad
#include <cmath>
#include <vector>

namespace sm
{
/** Two classic BBD choruses in one module.

    DIMENSION D  - fitted to the UADx Studio D Chorus (click-train measurements of all 16 button combinations):
        two delay lines (L -> A, R -> B), triangle LFO in antiphase, the wet of each line is fed to the
        OPPOSITE output and a high-passed, inverted copy to its own side (much stronger with button 4).
        Dry 0.701 (-3.08 dB). Fully linear, noiseless (as the UADx).
    JUNO-60      - from the published Juno-60 chorus specs (no reference plug-in available):
        mono sum -> two MN3009-style lines, triangle LFO in antiphase, I 0.513 Hz, II 0.863 Hz
        (1.66-5.35 ms), I+II 9.75 Hz vibrato (3.3-3.7 ms); BBD anti-alias filters and hiss. */
class Chorus : public Module
{
public:
    explicit Chorus (juce::AudioProcessorValueTreeState& s) : Module (s, "chorus")
    {
        mode = p ("mode"); type = p ("type"); dim = p ("dim"); dinput = p ("dinput");
        noise = p ("noise"); omix = p ("omix"); olvl = p ("olvl");
    }

    void prepare (double sr, int maxBlock, int numCh) override
    {
        Module::prepare (sr, maxBlock, numCh);
        len = 1; while (len < (int) (0.03 * sr) + 8) len <<= 1;
        for (auto& b : line) b.assign ((size_t) len, 0.0f);
        // Dimension D wet path (cross feed), measured: hp 55.7 / pk 146 / pk 7.35k / 3x lp
        static const Sec hc[6] { { 3, 55.674f, 0.0f, 0.36125f }, { 0, 145.915f, 4.9835f, 0.33353f }, { 0, 7350.86f, 8.0405f, 0.72793f },
                                 { 4, 11604.13f, 0.0f, 2.8244f }, { 4, 9463.77f, 0.0f, 2.5914f }, { 4, 3427.76f, 0.0f, 0.58196f } };
        for (int c = 0; c < 2; ++c) for (int k = 0; k < 6; ++k) design (dimEq[c][k], hc[k]);
        hcGain = juce::Decibels::decibelsToGain (-11.977f);
        static const Sec dryPk { 0, 90.0f, 1.2f, 0.4f };       // low-frequency lift of the dry path (unmodulated wet residue)
        for (int c = 0; c < 2; ++c) design (dimDry[c], dryPk);
        // Juno BBD filters (pre + post anti-alias, ~4th order around 9-10 kHz)
        static const Sec jf[2] { { 4, 9000.0f, 0.0f, 0.54f }, { 4, 11000.0f, 0.0f, 1.31f } };
        for (int c = 0; c < 2; ++c) for (int k = 0; k < 2; ++k) design (junoEq[c][k], jf[k]);
        static const Sec nf { 4, 7000.0f, 0.0f, 0.7f };
        design (noiseEq, nf);
        sameHP = onePole (750.0, true);
        dcHP = onePole (9.0, true);
        reset();
    }

    void reset() override
    {
        for (auto& b : line) std::fill (b.begin(), b.end(), 0.0f);
        w = 0; ph = 0.0;
        for (auto& c : dimEq) for (auto& f : c) f.reset();
        for (auto& c : junoEq) for (auto& f : c) f.reset();
        for (auto& f : dimDry) f.reset();
        noiseEq.reset();
        for (int c = 0; c < 2; ++c) { hpX[c] = hpY[c] = 0.0f; dcX[c] = dcY[c] = 0.0f; }
        lastMode = -1;
    }

    void process (juce::AudioBuffer<float>& buffer) override
    {
        const double fs = sampleRate;
        const int n = buffer.getNumSamples(), nch = juce::jmin (2, buffer.getNumChannels());
        float* L = buffer.getWritePointer (0);
        float* R = nch > 1 ? buffer.getWritePointer (1) : L;

        const bool isDim = mode->load() > 0.5f;
        const int dm = juce::jlimit (0, 15, (int) std::lround (dim->load()));
        const int jt = juce::jlimit (0, 2, (int) std::lround (type->load()));
        const int key = isDim ? 100 + dm : jt;
        if (key != lastMode) { lastMode = key; ph = 0.0; }

        double rate, lo, hi; float ks = 0.3162f; bool sine = false;
        if (isDim)
        {
            const Dm& d = dimTable[dm];
            rate = d.rate; lo = d.lo; hi = d.hi; ks = d.ks;
        }
        else
        {
            static const double jr[3] { 0.513, 0.863, 9.75 }, jl[3] { 1.66, 1.66, 3.3 }, jh[3] { 5.35, 5.35, 3.7 };
            rate = jr[jt]; lo = jl[jt]; hi = jh[jt]; sine = jt == 2;
        }
        const float mix = juce::jlimit (0.0f, 1.0f, omix->load() * 0.01f);
        const float outG = juce::Decibels::decibelsToGain (olvl->load());
        const bool mono = dinput->load() > 0.5f;
        const float nAmp = 0.0009f * std::pow (juce::jlimit (0.0f, 1.0f, noise->load() * 0.01f), 1.5f);   // max ~ -62 dBFS rms after filtering
        const double inc = rate / fs, loS = (lo - (isDim ? 0.051 : 0.0)) * 1e-3 * fs, spanS = (hi - lo) * 1e-3 * fs;
        const int mask = len - 1;

        for (int i = 0; i < n; ++i)
        {
            const float xl = L[i], xr = R[i];
            ph += inc; if (ph >= 1.0) ph -= 1.0;
            const double pa = ph, pb = ph + 0.5 >= 1.0 ? ph - 0.5 : ph + 0.5;
            auto shape = [sine] (double x) { return sine ? 0.5 - 0.5 * std::cos (juce::MathConstants<double>::twoPi * x)
                                                         : (x < 0.5 ? 2.0 * x : 2.0 - 2.0 * x); };
            const double dA = loS + spanS * shape (pa), dB = loS + spanS * shape (pb);

            float inA, inB;
            if (isDim) { if (mono) inA = inB = 0.5f * (xl + xr); else { inA = xl; inB = xr; } }
            else
            {
                float nz = 0.0f;
                if (nAmp > 0.0f) nz = noiseEq.process (nAmp * (rnd() * 2.0f - 1.0f) * 3.0f, 0);
                inA = inB = 0.5f * (xl + xr) + nz;
            }
            line[0][(size_t) w] = inA; line[1][(size_t) w] = inB;
            float wA = readFrac (line[0], dA, mask), wB = readFrac (line[1], dB, mask);
            w = (w + 1) & mask;

            float yl, yr;
            if (isDim)
            {
                if (dm == 0) { yl = xl; yr = xr; }
                else
                {
                    for (auto& f : dimEq[0]) wA = f.process (wA, 0);
                    for (auto& f : dimEq[1]) wB = f.process (wB, 1);
                    wA *= hcGain; wB *= hcGain;
                    const float hA = hp1 (wA, 0), hB = hp1 (wB, 1);
                    const float dl = mono ? 0.5f * (xl + xr) : xl, dr = mono ? 0.5f * (xl + xr) : xr;
                    const float dyl = 0.7012f * dimDry[0].process (dl, 0), dyr = 0.7012f * dimDry[1].process (dr, 1);
                    const float el = dyl + wB - ks * hA, er = dyr + wA - ks * hB;
                    yl = xl + (dc (el, 0) - xl) * mix;
                    yr = xr + (dc (er, 1) - xr) * mix;
                }
            }
            else
            {
                for (auto& f : junoEq[0]) wA = f.process (wA, 0);
                for (auto& f : junoEq[1]) wB = f.process (wB, 1);
                const float gd = juce::jmin (1.0f, 2.0f * (1.0f - mix)), gw = juce::jmin (1.0f, 2.0f * mix);
                yl = gd * xl + gw * wA;
                yr = gd * xr + gw * wB;
            }
            L[i] = yl * outG;
            if (nch > 1) R[i] = yr * outG;
        }
    }

private:
    struct Sec { int kind; float fc, g, q; };
    struct Dm { double rate, lo, hi; float ks; };
    // UADx Studio D Chorus, index = button bitmask (1,2,3,4 -> bits 0..3), measured triangle LFO
    static constexpr Dm dimTable[16] {
        { 0.2677, 5.985, 9.381, 0.3162f },   // off (unused)
        { 0.2677, 5.985, 9.381, 0.3162f },   // 1
        { 0.2681, 2.642, 7.558, 0.3162f },   // 2
        { 0.2677, 5.985, 9.381, 0.3162f },   // 1+2
        { 0.5600, 3.590, 6.673, 0.3162f },   // 3
        { 0.3636, 6.010, 9.411, 0.3162f },   // 1+3
        { 0.3636, 2.611, 7.510, 0.3162f },   // 2+3
        { 0.3636, 6.010, 9.410, 0.3162f },   // 1+2+3
        { 0.5606, 3.579, 6.673, 0.9441f },   // 4
        { 0.3636, 6.010, 9.410, 0.9441f },   // 1+4
        { 0.3636, 2.610, 7.510, 0.9441f },   // 2+4
        { 0.3636, 6.010, 9.410, 0.9441f },   // 1+2+4
        { 0.5600, 3.589, 6.673, 0.9441f },   // 3+4
        { 0.3636, 6.010, 9.410, 0.9441f },   // 1+3+4
        { 0.3636, 2.610, 7.511, 0.9441f },   // 2+3+4
        { 0.3636, 6.010, 9.410, 0.9441f },   // all
    };

    struct OnePole { float b0 = 1, b1 = 0, a1 = 0; };
    OnePole onePole (double fc, bool hp) const
    {
        const double k = std::tan (juce::MathConstants<double>::pi * fc / sampleRate);
        OnePole o; o.a1 = (float) ((k - 1.0) / (k + 1.0));
        if (hp) { o.b0 = (float) (1.0 / (k + 1.0)); o.b1 = -o.b0; }
        else    { o.b0 = (float) (k / (k + 1.0)); o.b1 = o.b0; }
        return o;
    }
    float hp1 (float x, int c) { const float y = sameHP.b0 * x + sameHP.b1 * hpX[c] - sameHP.a1 * hpY[c]; hpX[c] = x; hpY[c] = y; return y; }
    float dc (float x, int c)  { const float y = dcHP.b0 * x + dcHP.b1 * dcX[c] - dcHP.a1 * dcY[c]; dcX[c] = x; dcY[c] = y; return y; }

    float readFrac (const std::vector<float>& b, double d, int mask) const
    {
        double rp = (double) w - d; while (rp < 0.0) rp += len;
        const int i0 = (int) rp; const float fr = (float) (rp - i0);
        const float ym1 = b[(size_t) ((i0 - 1) & mask)], y0 = b[(size_t) (i0 & mask)], y1 = b[(size_t) ((i0 + 1) & mask)], y2 = b[(size_t) ((i0 + 2) & mask)];
        const float c1 = 0.5f * (y1 - ym1), c2 = ym1 - 2.5f * y0 + 2.0f * y1 - 0.5f * y2, c3 = 0.5f * (y2 - ym1) + 1.5f * (y0 - y1);
        return ((c3 * fr + c2) * fr + c1) * fr + y0;
    }

    void design (MatchedBiquad& f, const Sec& s) const
    {
        const double A = std::pow (10.0, s.g / 40.0), q = s.q;
        double num[3], den[3];
        switch (s.kind)
        {
            case 0: num[0] = 1; num[1] = A / q; num[2] = 1; den[0] = 1; den[1] = 1 / (A * q); den[2] = 1; break;
            case 3: num[0] = 1; num[1] = 0; num[2] = 0; den[0] = 1; den[1] = 1 / q; den[2] = 1; break;
            default: num[0] = 0; num[1] = 0; num[2] = 1; den[0] = 1; den[1] = 1 / q; den[2] = 1; break;
        }
        f.design (num, den, juce::jmin ((double) s.fc, 0.45 * sampleRate), sampleRate);
    }

    float rnd() { seed = seed * 1664525u + 1013904223u; return (float) (seed >> 8) * (1.0f / 16777216.0f); }

    std::atomic<float> *mode, *type, *dim, *dinput, *noise, *omix, *olvl;
    std::vector<float> line[2];
    int len = 1, w = 0, lastMode = -1;
    double ph = 0.0;
    MatchedBiquad dimEq[2][6], junoEq[2][2], dimDry[2], noiseEq;
    float hcGain = 1.0f;
    OnePole sameHP, dcHP;
    float hpX[2] {}, hpY[2] {}, dcX[2] {}, dcY[2] {};
    unsigned seed = 0x5eedu;
};
} // namespace sm
