#pragma once
#include "ModuleBase.h"
#include <cmath>

namespace sm
{
/** Teletronix LA-2A (tube, T4 opto cell) and UREI LA-3A (solid state, T4 cell).
    Static curves, knob laws, two-stage opto timing and the LA-2A tube colour are fitted to
    UADx LA-2A Gray and UADx LA-3A measurements (Measure/out/la2a_gray, la3a_uad).
    Knobs 0..100 match the UAD scales (LA-2A 0..100, LA-3A 0..10 shown x10). */
class OptoComp : public Module
{
public:
    enum class Kind { LA2A, LA3A };

    OptoComp (juce::AudioProcessorValueTreeState& s, Kind k) : Module (s, k == Kind::LA2A ? "la2a" : "la3a"), kind (k)
    {
        pr = p ("pr"); gain = p ("gain"); mode = p ("mode"); mix = p ("mix");
    }

    void prepare (double sr, int maxBlock, int numCh) override { Module::prepare (sr, maxBlock, numCh); reset(); }
    void reset() override { gf = gs = gq = env = 0.0f; for (auto& d : dc) d = {}; }

    void process (juce::AudioBuffer<float>& buffer) override
    {
        const bool la2a = kind == Kind::LA2A;
        const bool limit = mode->load() > 0.5f;
        const float prk = juce::jlimit (0.0f, 100.0f, pr->load());
        const float gk  = juce::jlimit (0.0f, 100.0f, gain->load());

        // ---- static curve (threshold on the input peak level in dBFS, ratio, knee) + deep-GR bend
        //      (LA-2A softens past ~23 dB GR, LA-3A limit hardens). Fitted through a sample-accurate
        //      simulation of this exact detector against the UAD renders (Measure/out/*, ±0.2 dB).
        float T, R, W, Gk = 99.0f, Sb = 1.0f, Kb = 0.0f, Goff = 0.0f;
        if (la2a)
        {
            if (! limit) { T = -5.4656f - 0.4461f * prk; R = 8.2618f; W = 9.2143f; Gk = 22.5973f; Sb = 0.7418f; Kb = 21.5678f; }
            else         { T = -6.7307f - 0.4253f * prk; R = 13.7066f; W = 9.7453f; Gk = 36.5554f; Sb = 0.3154f; Kb = 3.6692f; }
            if (prk < 30.0f) T += 0.0193f * (30.0f - prk) * (30.0f - prk);   // knob fully down = no reduction
        }
        else
        {
            const float u = prk * 0.1f;   // LA-3A dial 0..10
            static const float uT[4] { 3.0f, 5.0f, 7.0f, 9.0f };
            static const float tC[4] { -6.398f, -21.993f, -33.872f, -41.248f }, tL[4] { -6.487f, -22.082f, -34.317f, -41.693f };
            static const float rC[4] { 3.101f, 4.823f, 4.935f, 4.725f },       rL[4] { 3.314f, 3.314f, 2.925f, 2.925f };
            static const float wC[4] { 7.142f, 11.124f, 16.63f, 16.682f },     wL[4] { 5.481f, 5.481f, 5.093f, 5.093f };
            static const float gL[4] { 9.831f, 9.831f, 13.786f, 13.786f }, sL[4] { 1.554f, 1.554f, 2.092f, 2.092f }, kL[4] { 15.837f, 15.837f, 24.154f, 24.154f };
            auto lin = [&] (const float* t) {
                if (u <= uT[0]) return t[0] + (u - uT[0]) * (t[1] - t[0]) / (uT[1] - uT[0]);
                int i = 0; while (i < 2 && u > uT[i + 1]) ++i;
                return t[i] + (u - uT[i]) * (t[i + 1] - t[i]) / (uT[i + 1] - uT[i]); };
            auto clampT = [&] (const float* t) { return u <= uT[0] ? t[0] : (u >= uT[3] ? t[3] : lin (t)); };
            T = lin (limit ? tL : tC);
            if (u < uT[0]) T += 0.6f * (uT[0] - u) * (uT[0] - u);               // dial at 0 = no reduction
            R = juce::jmax (1.5f, limit ? clampT (rL) : lin (rC)); W = juce::jmax (0.5f, limit ? clampT (wL) : lin (wC));
            if (limit) { Gk = clampT (gL); Sb = clampT (sL); Kb = clampT (kL); Goff = -0.85f; }
        }
        const float slope = 1.0f - 1.0f / R, halfK = 0.5f * W;

        // ---- make-up gain law (dB)
        float G;
        if (la2a)
        {
            static const float kx[5] { 22.2f, 27.8f, 50.0f, 77.8f, 100.0f }, gy[5] { 2.49f, 5.7f, 17.85f, 28.38f, 39.13f };
            if (gk <= kx[0]) G = gk <= 0.5f ? -120.0f : gy[0] + 40.0f * std::log10 (gk / kx[0]);
            else { int i = 0; while (i < 3 && gk > kx[i + 1]) ++i; G = gy[i] + (gk - kx[i]) * (gy[i + 1] - gy[i]) / (kx[i + 1] - kx[i]); }
        }
        else G = -22.9f + 0.49f * gk;
        const float g = juce::Decibels::decibelsToGain (G + Goff, -120.0f);

        // ---- opto timing
        //  LA-2A: the slow (memory) part of the T4 cell holds at most ~5 dB, the fast part fills the rest;
        //         so light compression releases slowly, the top of heavy compression releases in ~60 ms.
        //  LA-3A: fixed fast/slow split. Both: a small very fast part = the GR ripple (odd harmonics).
        auto tc = [this] (float sec) { return 1.0f - std::exp (-1.0f / (float) (sec * sampleRate)); };
        const float cap   = 5.25711f, share = 0.75837f;
        const float shQ   = la2a ? 0.04f : 0.18f, rQ = tc (0.002f);
        const float aF = tc (la2a ? 0.00413f : 0.00031f), rF = tc (la2a ? 0.06283f : 0.06613f);
        const float aS = tc (la2a ? 0.0619f  : 0.00548f), rS = tc (la2a ? 0.47774f : 0.13666f);
        const float wet = juce::jlimit (0.0f, 1.0f, mix->load() * 0.01f);
        const float dcR = (float) std::exp (-juce::MathConstants<double>::twoPi * 5.0 / sampleRate);
        const float eRel = (float) std::exp (-1.0 / (0.03 * sampleRate));

        // LA-2A: extra 2nd harmonic of the gain-cell path once the input passes about -22 dBFS (scales with PR)
        float c2 = 0.0f;
        if (la2a)
        {
            static const float px[7] { 0.0f, 15.0f, 27.78f, 50.0f, 72.22f, 94.44f, 100.0f };
            static const float py[7] { -120.0f, -60.0f, -53.0f, -54.5f, -50.0f, -37.0f, -34.0f };
            int i = 0; while (i < 5 && prk > px[i + 1]) ++i;
            const float db = py[i] + (prk - px[i]) * (py[i + 1] - py[i]) / (px[i + 1] - px[i]);
            c2 = 2.0f * juce::Decibels::decibelsToGain (db, -120.0f);
        }

        const int n = buffer.getNumSamples(), nch = juce::jmin (2, buffer.getNumChannels());
        float* ch[2] { buffer.getWritePointer (0), nch > 1 ? buffer.getWritePointer (1) : nullptr };
        float grMin = 0.0f;
        for (int i = 0; i < n; ++i)
        {
            float pk = 0.0f;
            for (int c = 0; c < nch; ++c) pk = juce::jmax (pk, std::abs (ch[c][i]));
            const float d = 20.0f * std::log10 (pk + 1.0e-9f) - T;
            float a = d <= -halfK ? 0.0f : (d >= halfK ? slope * d : slope * (d + halfK) * (d + halfK) / (4.0f * halfK));
            if (Kb > 0.0f)
            {
                if (a >= Gk + 0.5f * Kb) a = Gk + Sb * (a - Gk);
                else if (a > Gk - 0.5f * Kb) { const float v = a - Gk + 0.5f * Kb; a -= (1.0f - Sb) * v * v / (2.0f * Kb); }
                a = juce::jlimit (0.0f, 60.0f, a);
            }
            const float g0 = -a;
            const float tq = shQ * g0; gq += (tq - gq) * (tq < gq ? aF : rQ);
            const float gr = (1.0f - shQ) * g0;
            if (la2a)
            {
                const float ts = juce::jmax (gr, -cap);
                gs += (ts - gs) * (ts < gs ? aS : rS);
                const float tf = juce::jmin (0.0f, gr - gs);
                gf += (tf - gf) * (tf < gf ? aF : rF);
            }
            else
            {
                const float tf = (1.0f - share) * gr, ts = share * gr;
                gf += (tf - gf) * (tf < gf ? aF : rF);
                gs += (ts - gs) * (ts < gs ? aS : rS);
            }
            const float grDb = gf + gs + gq;
            grMin = juce::jmin (grMin, grDb);
            const float gg = g * juce::Decibels::decibelsToGain (grDb);

            float k2 = 0.0f;
            if (la2a)
            {
                env = juce::jmax (pk, env * eRel);
                const float le = 20.0f * std::log10 (env + 1.0e-9f);
                const float on = juce::jlimit (0.0f, 1.0f, (le + 24.0f) / 3.0f);
                k2 = c2 * on * on * (3.0f - 2.0f * on) * juce::Decibels::decibelsToGain (-0.44f * juce::jmax (0.0f, le + 18.0f)) / (env + 1.0e-6f);
            }

            for (int c = 0; c < nch; ++c)
            {
                const float dry = ch[c][i];
                float y = (dry + k2 * dry * dry) * gg;
                if (la2a)
                {
                    y = y + 0.01089f * y * y;                                       // tube stage: H2 grows with level
                    const float lim = y > 0.0f ? 1.6257f : 2.1373f;                 // asymmetric output stage, ~+7.6 dBFS max
                    y = y / std::pow (1.0f + std::pow (std::abs (y) / lim, 6.1259f), 1.0f / 6.1259f);
                    auto& z = dc[c];
                    const float o = y - z.x1 + dcR * z.y1; z.x1 = y; z.y1 = o; y = o;
                }
                ch[c][i] = dry + (y - dry) * wet;
            }
        }
        meterGR.store (grMin);
        measureOutput (buffer);
    }

private:
    Kind kind;
    std::atomic<float>* pr = nullptr; std::atomic<float>* gain = nullptr; std::atomic<float>* mode = nullptr; std::atomic<float>* mix = nullptr;
    float gf = 0.0f, gs = 0.0f, gq = 0.0f, env = 0.0f;
    struct Dc { float x1 = 0.0f, y1 = 0.0f; } dc[2];
};
} // namespace sm
