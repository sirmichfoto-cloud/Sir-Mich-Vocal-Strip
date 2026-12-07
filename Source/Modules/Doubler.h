#pragma once
#include "ModuleBase.h"
#include "EqModule.h"     // MatchedBiquad
#include <cmath>
#include <vector>
#include <string>

namespace sm
{
/** 2/4-voice doubler, fitted to Waves Doubler2/4 (impulse + sine measurements).

    Each voice is a delay-line pitch shifter: the read point drifts through a 10.2 ms window centred on
    the voice delay (linear interpolation, as measured), and when it reaches the window edge it jumps by
    ~one window to the best-correlated position (pitch-synchronous splice, so sustained tones stay clean).
    Detune +/-100 c plus a triangle pitch LFO (depth +/-200 c, LFO frequency = rate / 2 as in Waves).
    Feedback around each voice delay with a 1st-order high-pass (16 Hz) in the loop.
    Pan: sin/cos constant power (centre -3 dB). Voice EQ: 1st-order shelves (Waves 101 Hz / 1306 Hz
    knob positions -> 88.8 Hz / 1375 Hz corners) plus the Waves EQ-stage top-end roll-off. */
class Doubler : public Module
{
public:
    explicit Doubler (juce::AudioProcessorValueTreeState& s) : Module (s, "doubler")
    {
        voices = p ("voices"); fb = p ("fb"); lo = p ("lo"); hi = p ("hi"); mix = p ("mix");
        for (int v = 0; v < 4; ++v)
        {
            const std::string n = "v" + std::to_string (v + 1);
            det[v] = p ((n + "det").c_str()); dly[v] = p ((n + "dly").c_str()); pan[v] = p ((n + "pan").c_str());
            gain[v] = p ((n + "gain").c_str()); md[v] = p ((n + "md").c_str()); mr[v] = p ((n + "mr").c_str());
        }
    }

    void prepare (double sr, int maxBlock, int numCh) override
    {
        Module::prepare (sr, maxBlock, numCh);
        len = 1; while (len < (int) (0.16 * sr) + 64) len <<= 1;
        for (auto& v : vc) { v.buf.assign ((size_t) len, 0.0f); }
        win = 0.0102 * sr; xf = (int) std::round (0.004 * sr); corrN = (int) std::round (0.005 * sr); search = (int) std::round (0.001 * sr);
        hpA = std::exp (-2.0 * juce::MathConstants<double>::pi * 16.0 / sr);
        eqKey = 1e9f;
        // EQ-stage top roll-off (2nd-order low-pass 25.1 kHz q 0.503, matched to the band below Nyquist)
        { const double num[3] { 0, 0, 1 }, den[3] { 1, 1 / 0.503, 1 }; for (auto& f : droop) f.design (num, den, 25140.0, sr); }
        reset();
    }

    void reset() override
    {
        for (auto& v : vc) { std::fill (v.buf.begin(), v.buf.end(), 0.0f); v.off = 0.0; v.oldOff = 0.0; v.xfLeft = 0; v.lfo = 0.0; v.dSm = -1.0; v.hpX = v.hpY = 0.0f; v.y = 0.0f; }
        w = 0;
        for (int c = 0; c < 2; ++c) { loX[c] = loY[c] = hiX[c] = hiY[c] = 0.0f; }
        for (auto& f : droop) f.reset();
    }

    void process (juce::AudioBuffer<float>& buffer) override
    {
        const double fs = sampleRate;
        const int n = buffer.getNumSamples(), nch = juce::jmin (2, buffer.getNumChannels());
        float* L = buffer.getWritePointer (0);
        float* R = nch > 1 ? buffer.getWritePointer (1) : L;
        const int nv = voices->load() > 0.5f ? 4 : 2;
        const float m = juce::jlimit (0.0f, 1.0f, mix->load() * 0.01f);
        const float gd = juce::jmin (1.0f, 2.0f * (1.0f - m)), gw = juce::jmin (1.0f, 2.0f * m);
        const float fbG = juce::jlimit (0.0f, 1.0f, fb->load() * 0.01f);
        const float gLo = lo->load(), gHi = hi->load();
        const bool eqOn = std::abs (gLo) > 0.05f || std::abs (gHi) > 0.05f;
        if (std::abs (gLo - eqKeyL) + std::abs (gHi - eqKey) > 0.01f) { eqKeyL = gLo; eqKey = gHi; designShelves (gLo, gHi); }

        float vgL[4], vgR[4]; double ratioBase[4], lfoInc[4], lfoDepth[4], dTarget[4];
        for (int v = 0; v < nv; ++v)
        {
            const float g = juce::Decibels::decibelsToGain (gain[v]->load(), -100.0f);
            const double th = (juce::jlimit (-45.0f, 45.0f, pan[v]->load()) + 45.0f) * juce::MathConstants<double>::pi / 180.0;
            vgL[v] = g * (float) std::cos (th); vgR[v] = g * (float) std::sin (th);
            ratioBase[v] = juce::jlimit (-100.0f, 100.0f, det[v]->load());
            lfoDepth[v] = juce::jlimit (-200.0f, 200.0f, md[v]->load());
            lfoInc[v] = 0.5 * juce::jlimit (0.05f, 400.0f, mr[v]->load()) / fs;
            dTarget[v] = juce::jlimit (0.0f, 100.0f, dly[v]->load()) * 1e-3 * fs;
        }
        const double glide = 1.0 - std::exp (-1.0 / (0.05 * fs));
        const int mask = len - 1;

        for (int i = 0; i < n; ++i)
        {
            const float x = 0.5f * (L[i] + R[i]);
            float wl = 0.0f, wr = 0.0f;
            for (int v = 0; v < nv; ++v)
            {
                Voice& V = vc[v];
                // write input + feedback (high-passed) into this voice's line
                const float fbIn = V.y * fbG;
                const float hpo = (float) hpA * (V.hpY + fbIn - V.hpX); V.hpX = fbIn; V.hpY = hpo;
                V.buf[(size_t) w] = x + hpo;

                if (V.dSm < 0.0) V.dSm = dTarget[v];
                V.dSm += glide * (dTarget[v] - V.dSm);
                V.lfo += lfoInc[v]; if (V.lfo >= 1.0) V.lfo -= 1.0;
                const double tri = V.lfo < 0.5 ? 4.0 * V.lfo - 1.0 : 3.0 - 4.0 * V.lfo;   // -1..1
                const double cents = ratioBase[v] + lfoDepth[v] * tri;
                const double ratio = std::pow (2.0, cents / 1200.0);
                const bool shifting = std::abs (cents) > 0.01 || V.off != 0.0;

                double centre = V.dSm;
                if (shifting) centre = juce::jmax (centre, 0.5 * win + 2.0);
                V.off -= (ratio - 1.0);
                if (V.xfLeft == 0)
                {
                    if (V.off < -0.5 * win) splice (V, centre, +1, mask);
                    else if (V.off > 0.5 * win) splice (V, centre, -1, mask);
                }
                if (std::abs (cents) <= 0.01 && V.xfLeft == 0 && std::abs (V.off) < 1e-9) V.off = 0.0;

                float y = read (V.buf, centre + V.off, mask);
                if (V.xfLeft > 0)
                {
                    V.oldOff -= (ratio - 1.0);
                    const float a = (float) V.xfLeft / (float) xf;               // old part, 1 -> 0
                    const float go = a, gn = 1.0f - a;                              // correlated splice -> equal-gain fade
                    y = gn * y + go * read (V.buf, centre + V.oldOff, mask);
                    --V.xfLeft;
                }
                V.y = y;
                wl += vgL[v] * y; wr += vgR[v] * y;
            }
            w = (w + 1) & mask;

            if (eqOn)
            {
                wl = shelf (wl, 0); wr = shelf (wr, 1);
                wl = droop[0].process (wl, 0); wr = droop[1].process (wr, 1);
            }
            L[i] = gd * L[i] + gw * wl;
            if (nch > 1) R[i] = gd * R[i] + gw * wr;
        }
    }

private:
    struct Voice
    {
        std::vector<float> buf;
        double off = 0.0, oldOff = 0.0, lfo = 0.0, dSm = -1.0;
        int xfLeft = 0;
        float hpX = 0.0f, hpY = 0.0f, y = 0.0f;
    };

    float read (const std::vector<float>& b, double d, int mask) const
    {
        double rp = (double) w - juce::jmax (1.0, d);
        while (rp < 0.0) rp += len;
        const int i0 = (int) rp; const float fr = (float) (rp - i0);
        const float a = b[(size_t) (i0 & mask)], c = b[(size_t) ((i0 + 1) & mask)];
        return a + fr * (c - a);
    }

    /** Jump the read point by about one window (dir +1 = later in the line / longer delay), choosing the
        jump within +/-1 ms that best matches the waveform under the current read point. */
    void splice (Voice& V, double centre, int dir, int mask)
    {
        const double cur = centre + V.off;
        double cc[256]; const int ns = juce::jmin (127, search);
        int best = 0; double bestC = -1e30;
        for (int s = -ns; s <= ns; ++s)
        {
            const double cand = cur + dir * (win + s);
            double c = -1e30;
            if (cand >= 1.0 && cand <= len - corrN - 4)
            {
                c = 0.0; double e = 1e-12;
                for (int k = 0; k < corrN; k += 2) { const float b = read (V.buf, cand - k, mask); c += (double) read (V.buf, cur - k, mask) * b; e += (double) b * b; }
                c /= std::sqrt (e);
            }
            cc[s + ns] = c;
            if (c > bestC) { bestC = c; best = s; }
        }
        double frac = 0.0;   // parabolic refinement of the best lag
        if (best > -ns && best < ns && cc[best + ns - 1] > -1e29 && cc[best + ns + 1] > -1e29)
        {
            const double a = cc[best + ns - 1], b = cc[best + ns], c = cc[best + ns + 1], den = a - 2 * b + c;
            if (den < 0) frac = juce::jlimit (-0.5, 0.5, 0.5 * (a - c) / den);
        }
        V.oldOff = V.off;
        V.off += dir * (win + best + frac);
        V.xfLeft = xf;
    }

    // 1st-order shelves (bilinear, prewarped), boost/cut symmetric
    void designShelves (float gl, float gh)
    {
        auto lowShelf = [this] (double fc, double gDb, Sh& s)
        {
            const double A = std::pow (10.0, gDb / 20.0), sA = std::sqrt (A);
            const double K = std::tan (juce::MathConstants<double>::pi * fc / sampleRate);
            // H(s) = (s + wc*sqrt(A)) / (s + wc/sqrt(A))
            const double z = K * sA, pp = K / sA;
            s.b0 = (float) ((1 + z) / (1 + pp)); s.b1 = (float) ((z - 1) / (1 + pp)); s.a1 = (float) ((pp - 1) / (1 + pp));
        };
        auto highShelf = [this] (double fc, double gDb, Sh& s)
        {
            const double A = std::pow (10.0, gDb / 20.0), sA = std::sqrt (A);
            const double K = std::tan (juce::MathConstants<double>::pi * fc / sampleRate);
            // H(s) = A * (s + wc/sqrt(A)) / (s + wc*sqrt(A))
            const double z = K / sA, pp = K * sA;
            s.b0 = (float) (A * (1 + z) / (1 + pp)); s.b1 = (float) (A * (z - 1) / (1 + pp)); s.a1 = (float) ((pp - 1) / (1 + pp));
        };
        lowShelf (88.8, gl, shLo); highShelf (1374.6, gh, shHi);
    }
    float shelf (float x, int c)
    {
        float y = shLo.b0 * x + shLo.b1 * loX[c] - shLo.a1 * loY[c]; loX[c] = x; loY[c] = y;
        float z = shHi.b0 * y + shHi.b1 * hiX[c] - shHi.a1 * hiY[c]; hiX[c] = y; hiY[c] = z;
        return z;
    }

    struct Sh { float b0 = 1, b1 = 0, a1 = 0; };
    std::atomic<float> *voices, *fb, *lo, *hi, *mix;
    std::atomic<float> *det[4], *dly[4], *pan[4], *gain[4], *md[4], *mr[4];
    Voice vc[4];
    int len = 1, w = 0, xf = 192, corrN = 240, search = 48;
    double win = 490.0, hpA = 0.998;
    Sh shLo, shHi; float loX[2] {}, loY[2] {}, hiX[2] {}, hiY[2] {};
    MatchedBiquad droop[2];
    float eqKey = 1e9f, eqKeyL = 1e9f;
};
} // namespace sm
