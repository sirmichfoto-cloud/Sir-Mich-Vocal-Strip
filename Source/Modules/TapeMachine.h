#pragma once
#include "ModuleBase.h"
#include "EqModule.h"     // MatchedBiquad
#include "TapeData.h"
#include <random>

namespace sm
{
/** Two-track mastering tape machine ("Tape Saturation", Real Tape Sound).

    Fitted to the UADx Ampex ATR-102 (Measure/out/atr_uad):
      input transformer (LF flux distortion + HP)  ->  record level / cal level
      -> LF flux saturation (NAB 3180us record boost, its own soft clip)
      -> record pre-emphasis -> tape: Rayleigh hysteresis term (k*u*|u|: expansion + 3rd harmonic at low level)
         + soft saturation -> de-emphasis
      -> reproduce response per speed/tape (head bump, gap loss) + CCIR / head width / bias deltas
      -> hiss & hum, wow & flutter, repro level, auto gain. */
class TapeMachine : public Module
{
public:
    explicit TapeMachine (juce::AudioProcessorValueTreeState& s) : Module (s, "tapesat")
    {
        speed = p ("speed"); tape = p ("tape"); head = p ("head"); lvl = p ("lvl"); emph = p ("emph");
        in = p ("input"); out = p ("out"); autog = p ("autog"); bias = p ("bias"); wow = p ("wow");
        noise = p ("noise"); xfmr = p ("xfmr"); mix = p ("mix");
    }

    void prepare (double sr, int maxBlock, int numCh) override
    {
        Module::prepare (sr, maxBlock, numCh);
        delayLen = (int) std::ceil (0.05 * sr) + 8;
        for (auto& d : dly) d.assign ((size_t) delayLen, 0.0f);
        cfgKey = -1;
        reset();
    }

    void reset() override
    {
        for (int c = 0; c < 2; ++c)
        {
            phi[c] = 0.0; xh1[c] = xh2[c] = yh1[c] = yh2[c] = 0.0;
            for (auto& b : pre1) b.reset();
            for (auto& b : post1) b.reset();
            pre2.reset(); post2.reset();
            for (auto& b : pb) b.reset();
            nlf[c] = 0.0f;
        }
        for (auto& d : dly) std::fill (d.begin(), d.end(), 0.0f);
        wpos = 0; wowPh = 0.0; wowN1 = wowN2 = 0.0; wowD = 0.0; humPh = 0.0;
    }

    void process (juce::AudioBuffer<float>& buffer) override
    {
        const int si = juce::jlimit (0, 3, (int) std::lround (speed->load()));
        static const int tapeMap[4] { 3, 1, 2, 0 };                      // GUI: GP9 456 900 250 -> data: 250 456 900 GP9
        const int ti = tapeMap[juce::jlimit (0, 3, (int) std::lround (tape->load()))];
        const int hi = juce::jlimit (0, 2, (int) std::lround (head->load()));
        const int ci = juce::jlimit (0, 3, (int) std::lround (lvl->load()));
        const bool ccir = emph->load() > 0.5f;
        const bool ccirOn = ccir; (void) ccirOn;
        const float b = juce::jlimit (-1.0f, 1.0f, bias->load() / 50.0f);
        const int bq = (int) std::lround (b * 20.0f);                    // bias quantised for the EQ redesign
        const int key = si | (ti << 2) | (hi << 4) | ((ccir ? 1 : 0) << 6) | ((bq + 32) << 7);
        if (key != cfgKey) configure (si, ti, hi, ccir, bq / 20.0f), cfgKey = key;

        const auto& S = tapeSpeed[si];
        const auto& T = tapeNL[si][ti];
        // bias: under-bias = more hysteresis / earlier saturation, over-bias = cleaner and quieter
        const float kB = T.k * (b < 0 ? 1.0f + (-b) * (biasNL.kUnder - 1.0f) : 1.0f + b * (biasNL.kOver - 1.0f));
        const float LB = T.L * (b < 0 ? 1.0f + (-b) * (biasNL.lUnder - 1.0f) : 1.0f + b * (biasNL.lOver - 1.0f));
        const float invL = 1.0f / LB, invN = 1.0f / T.n, invL2 = 1.0f / S.L2, invN2 = 1.0f / S.n2;

        static const float calDb[4] { 3.0f, 6.0f, 7.5f, 9.0f };
        const float recDb = in->load();
        const float drive = juce::Decibels::decibelsToGain (recDb + calDb[ci] - 6.0f);
        const float invCal = juce::Decibels::decibelsToGain (6.0f - calDb[ci]);
        const float outG = juce::Decibels::decibelsToGain (out->load() - (autog->load() > 0.5f ? recDb : 0.0f));
        const bool useX = xfmr->load() > 0.5f;
        const double cphi = 1.0 - std::exp (-2.0 * juce::MathConstants<double>::pi * 10.0 / sampleRate);
        const float wet = juce::jlimit (0.0f, 1.0f, mix->load() * 0.01f);

        // wow & flutter: 0..100 %, 10 % = the measured machine
        const float wAmt = std::pow (juce::jmax (0.0f, wow->load()) / 10.0f, 1.5f);
        const bool doWow = wAmt > 1.0e-4f;
        const double ips = S.ips;
        const double wowF = 0.13467 * ips;                               // capstan / reel component (Hz)
        const double wowSine = wAmt * S.wowSine * 1.0e-2, wowRnd = wAmt * S.wowRand * 1.0e-2;
        const double wowLP = 1.0 - std::exp (-2.0 * juce::MathConstants<double>::pi * (0.35 * ips / 7.5 + 0.3) / sampleRate);
        const double leak = 1.0 / (0.5 * sampleRate);
        const double d0 = 0.005 * sampleRate;
        const double wowNorm = 2.0 / std::sqrt (wowLP);

        // hiss & hum
        const bool doNoise = noise->load() > 0.5f;
        const float hissG = 5.2e-5f * std::sqrt ((float) (sampleRate / 48000.0)) * (S.ips > 20.0f ? 0.78f : 1.0f);   // white, -129.5 dB/Hz
        const float lfG = S.lfNoise, lfC = 1.0f - std::exp (-2.0f * juce::MathConstants<float>::pi * 50.0f / (float) sampleRate);
        const double humInc = 60.0 / sampleRate;

        const int n = buffer.getNumSamples(), nch = juce::jmin (2, buffer.getNumChannels());
        for (int i = 0; i < n; ++i)
        {
            // shared modulators
            double dsamp = 0.0;
            if (doWow)
            {
                wowPh += wowF / sampleRate; if (wowPh >= 1.0) wowPh -= 1.0;
                const double g = gauss() ;
                wowN1 += wowLP * (g - wowN1); wowN2 += wowLP * (wowN1 - wowN2);
                const double dev = wowSine * std::sin (juce::MathConstants<double>::twoPi * wowPh) + wowRnd * wowN2 * wowNorm;
                wowD += -dev / sampleRate - wowD * leak;                  // time offset (s)
                dsamp = juce::jlimit (-0.0045 * sampleRate, 0.04 * sampleRate, wowD * sampleRate);
            }
            float hum = 0.0f;
            if (doNoise)
            {
                humPh += humInc; if (humPh >= 1.0) humPh -= 1.0;
                const double a = juce::MathConstants<double>::twoPi * humPh;
                hum = 7.95e-5f * (float) (std::sin (a) + std::sin (2.0 * a + 0.7));
            }

            for (int c = 0; c < nch; ++c)
            {
                float* d = buffer.getWritePointer (c);
                const float dry = d[i];
                double x = dry;

                // input transformer
                if (useX)
                {
                    phi[c] += cphi * (x - phi[c]);
                    x = x + S.xa * phi[c] * phi[c] + S.xb * x * x;
                    const double h1 = xA1 * (x - xh1[c]) + xA1p * yh1[c];       // 29.9 Hz 1st-order HP
                    xh1[c] = x; yh1[c] = h1;
                    const double h2 = xB1 * (h1 - xh2[c]) + xB1p * yh2[c];      // 5.9 Hz
                    xh2[c] = h1; yh2[c] = h2;
                    x = h2;
                }

                // record
                float u = (float) x * drive;

                if (doWow)
                {
                    auto& buf = dly[(size_t) c];
                    buf[(size_t) wpos] = u;
                    const double rp = (double) wpos - (d0 + dsamp);
                    double r = rp; while (r < 0) r += delayLen;
                    const int i0 = (int) r; const float fr = (float) (r - i0);
                    const float ym1 = buf[(size_t) ((i0 - 1 + delayLen) % delayLen)], y0 = buf[(size_t) i0],
                                y1 = buf[(size_t) ((i0 + 1) % delayLen)], y2 = buf[(size_t) ((i0 + 2) % delayLen)];
                    // 4-point Hermite (read is behind the write position: newer samples have lower delay)
                    const float c1 = 0.5f * (y1 - ym1), c2 = ym1 - 2.5f * y0 + 2.0f * y1 - 0.5f * y2, c3 = 0.5f * (y2 - ym1) + 1.5f * (y0 - y1);
                    u = ((c3 * fr + c2) * fr + c1) * fr + y0;
                }

                // LF flux saturation (NAB 3180us record boost)
                if (S.hasLF && ! ccir)
                {
                    float t = pre2.process (u, c);
                    t = t / std::pow (1.0f + std::pow (std::abs (t) * invL2, S.n2), invN2);
                    u = post2.process (t, c);
                }
                // record pre-emphasis -> tape -> de-emphasis
                for (int k = 0; k < 2; ++k) u = pre1[k].process (u, c);
                float v = u + kB * u * std::abs (u) + T.c2 * u * u;
                v = v / std::pow (1.0f + std::pow (std::abs (v) * invL, T.n), invN);
                for (int k = 1; k >= 0; --k) v = post1[k].process (v, c);
                float y = v * invCal;                                       // remove the cal-level drive, keep the record level

                if (doNoise)
                {
                    nlf[c] += lfC * ((float) gauss() - nlf[c]);
                    y += hissG * ((float) gauss() + lfG * nlf[c]);
                }

                // reproduce response
                for (int k = 0; k < nPb; ++k) y = pb[k].process (y, c);
                y = y * pbGain + hum;

                y *= outG;
                d[i] = dry + (y - dry) * wet;
            }
            if (doWow) wpos = (wpos + 1) % delayLen;
        }
        measureOutput (buffer);
    }

private:
    std::atomic<float> *speed, *tape, *head, *lvl, *emph, *in, *out, *autog, *bias, *wow, *noise, *xfmr, *mix;

    int cfgKey = -1;
    MatchedBiquad pre1[2], post1[2], pre2, post2;
    static constexpr int maxPb = 24;
    MatchedBiquad pb[maxPb];
    int nPb = 0; float pbGain = 1.0f;
    double xA1 = 0, xA1p = 0, xB1 = 0, xB1p = 0;
    double phi[2] {}, xh1[2] {}, xh2[2] {}, yh1[2] {}, yh2[2] {};
    float nlf[2] {};

    std::vector<float> dly[2];
    int delayLen = 0, wpos = 0;
    double wowPh = 0, wowN1 = 0, wowN2 = 0, wowD = 0, humPh = 0;
    std::mt19937 rng { 0x5eed };
    std::normal_distribution<float> nd { 0.0f, 1.0f };
    double gauss() { return (double) nd (rng); }

    static void setRBJShelf (MatchedBiquad& f, bool low, double fc, double g, double q, double fs, bool inverse)
    {
        fc = juce::jmin (fc, 0.45 * fs);
        const double A = std::pow (10.0, g / 40.0), w = 2.0 * juce::MathConstants<double>::pi * fc / fs;
        const double cs = std::cos (w), al = std::sin (w) / (2.0 * q), sA = 2.0 * std::sqrt (A) * al;
        double b0, b1, b2, a0, a1, a2;
        if (low) { b0 = A * ((A + 1) - (A - 1) * cs + sA); b1 = 2 * A * ((A - 1) - (A + 1) * cs); b2 = A * ((A + 1) - (A - 1) * cs - sA);
                   a0 = (A + 1) + (A - 1) * cs + sA; a1 = -2 * ((A - 1) + (A + 1) * cs); a2 = (A + 1) + (A - 1) * cs - sA; }
        else     { b0 = A * ((A + 1) + (A - 1) * cs + sA); b1 = -2 * A * ((A - 1) + (A + 1) * cs); b2 = A * ((A + 1) + (A - 1) * cs - sA);
                   a0 = (A + 1) - (A - 1) * cs + sA; a1 = 2 * ((A - 1) - (A + 1) * cs); a2 = (A + 1) - (A - 1) * cs - sA; }
        if (inverse) { std::swap (b0, a0); std::swap (b1, a1); std::swap (b2, a2); }
        f.b0 = b0 / a0; f.b1 = b1 / a0; f.b2 = b2 / a0; f.a1 = a1 / a0; f.a2 = a2 / a0;
    }

    void addSec (const TSec& s, float scale)
    {
        if (nPb >= maxPb) return;
        auto& f = pb[nPb];
        const double fs = sampleRate;
        const double A = std::pow (10.0, (double) s.g * scale / 40.0), sA = std::sqrt (A), q = s.q;
        double num[3], den[3];
        switch (s.kind)
        {
            case 0: num[0] = 1; num[1] = A / q; num[2] = 1; den[0] = 1; den[1] = 1 / (A * q); den[2] = 1; break;
            case 1: num[0] = A; num[1] = A * sA / q; num[2] = A * A; den[0] = A; den[1] = sA / q; den[2] = 1; break;
            case 2: num[0] = A * A; num[1] = A * sA / q; num[2] = A; den[0] = 1; den[1] = sA / q; den[2] = A; break;
            case 3: num[0] = 1; num[1] = 0; num[2] = 0; den[0] = 1; den[1] = 1 / q; den[2] = 1; break;
            case 4: num[0] = 0; num[1] = 0; num[2] = 1; den[0] = 1; den[1] = 1 / q; den[2] = 1; break;
            default:
            {   // 1st-order HP (5) / LP (6), bilinear with prewarp
                const double k = std::tan (juce::MathConstants<double>::pi * juce::jmin ((double) s.fc, 0.45 * fs) / fs);
                if (s.kind == 5) { f.b0 = 1 / (1 + k); f.b1 = -f.b0; }
                else             { f.b0 = k / (1 + k); f.b1 = f.b0; }
                f.b2 = 0; f.a1 = (k - 1) / (k + 1); f.a2 = 0;
                ++nPb; return;
            }
        }
        f.design (num, den, s.fc, fs);
        ++nPb;
    }

    void configure (int si, int ti, int hi, bool ccir, float b)
    {
        const double fs = sampleRate;
        const auto& S = tapeSpeed[si];
        setRBJShelf (pre1[0], true,  S.lfF, S.lfG, S.lfQ, fs, false); setRBJShelf (post1[0], true,  S.lfF, S.lfG, S.lfQ, fs, true);
        setRBJShelf (pre1[1], false, S.hfF, S.hfG, 0.7071, fs, false); setRBJShelf (post1[1], false, S.hfF, S.hfG, 0.7071, fs, true);
        setRBJShelf (pre2, true, S.lf2F, S.lf2G, 0.7071, fs, false);  setRBJShelf (post2, true, S.lf2F, S.lf2G, 0.7071, fs, true);

        nPb = 0; double g = 0.0;
        const auto& R = tapeResp[si][ti];
        for (int k = 0; k < R.n; ++k) addSec (R.s[k], 1.0f);
        g += R.gain;
        if (ccir && S.ccir >= 0) { const auto& C = tapeDelta[S.ccir]; for (int k = 0; k < C.n; ++k) addSec (C.s[k], 1.0f); g += C.gain; }
        if (hi != 1 && si >= 2) { const auto& H = tapeDelta[hi == 0 ? dHeadQuarter : dHeadOne]; for (int k = 0; k < H.n; ++k) addSec (H.s[k], 1.0f); g += H.gain; }
        if (std::abs (b) > 1.0e-3f)
        {
            const auto& B = tapeDelta[b < 0 ? dBiasUnder : dBiasOver];
            for (int k = 0; k < B.n; ++k) addSec (B.s[k], std::abs (b));
            g += B.gain * std::abs (b);
        }
        pbGain = (float) std::pow (10.0, g / 20.0);
        for (int k = 0; k < nPb; ++k) pb[k].reset();

        // transformer high-passes (1st order, bilinear)
        auto hp = [fs] (double fc, double& a, double& ap) { const double k = std::tan (juce::MathConstants<double>::pi * fc / fs); a = 1 / (1 + k); ap = (1 - k) / (1 + k); };
        hp (29.936, xA1, xA1p); hp (5.882, xB1, xB1p);
    }
};
} // namespace sm
