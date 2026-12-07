#pragma once
#include "ModuleBase.h"
#include <juce_dsp/juce_dsp.h>

namespace sm
{
/** UREI/UA 1176-style FET limiter.
    BLUESTRIPE = Rev A, BLACKFACE = 1176LN Rev E. ALL = all ratio buttons pressed ("nuke").

    Knob laws match the UADx plug-ins: Input/Output 0..100 map to the same attenuator curve
    (-inf .. 0 dB), Attack/Release 1..7 (7 = fastest).
    Static curve, timing and distortion are fitted to UADx 1176 Rev A / 1176LN Rev E measurements
    (Measure/out/1176_revA, 1176_revE); ALL mode is derived from the Waves CLA-76 "All" measurements. */
class Fet1176 : public Module
{
public:
    struct Curve { float thrDb, ratio, kneeDb, gainDb; };   // detector threshold (input+knob, dBFS peak), ratio, knee, gain below threshold

    struct Voicing
    {
        // index: 0=4:1 1=8:1 2=12:1 3=20:1 4=ALL
        Curve revA[5] { { -57.88f, 5.68f, 7.15f, 33.11f }, { -55.41f, 10.03f, 3.59f, 33.33f }, { -55.12f, 15.63f, 1.88f, 33.43f },
                        { -53.77f, 31.95f, 2.80f, 33.48f }, { -56.70f, 15.63f, 0.30f, 34.45f } };
        Curve revE[5] { { -54.88f, 5.73f, 5.68f, 30.30f }, { -52.30f, 10.02f, 2.82f, 29.73f }, { -51.36f, 15.06f, 1.06f, 29.90f },
                        { -50.73f, 28.19f, 3.45f, 30.79f }, { -52.96f, 15.06f, 0.30f, 30.90f } };
        // timing (seconds) at knob 1 / 4 / 7, log-interpolated in between
        float attA[3] { 1.2e-3f, 0.40e-3f, 0.06e-3f }, attE[3] { 1.4e-3f, 0.55e-3f, 0.05e-3f };
        float relA[3] { 1.234f, 0.610f, 0.080f },     relE[3] { 1.550f, 0.650f, 0.056f };
        // slow (program dependent) part of the gain reduction: share, attack, release.
        // Rev A: slow path with a slow attack (the attack "tail"); Rev E: fast-charging slow path -> long release tail.
        float slowShareA = 0.13f, slowAttA = 0.09f, slowRelA = 1.6f;
        float slowShareE = 0.20f, slowAttE = 0.0008f, slowRelE = 1.20f;
        // distortion: base amp + FET term that grows with gain reduction (output-referred, before the output attenuator)
        float h2 = 1.0e-3f, h2Fet = 5.5e-3f, h3 = 0.0f, h3Fet = 6.0e-3f, allDistMul = 1.5f, distMulE = 1.4f;
    };

    explicit Fet1176 (juce::AudioProcessorValueTreeState& s) : Module (s, "fet")
    {
        rev = p ("rev"); in = p ("in"); out = p ("out"); att = p ("att"); rel = p ("rel");
        ratio = p ("ratio"); mix = p ("mix");
    }

    Voicing v;

    /** UADx 1176 attenuator law: 0..1 -> dB (0 = -inf). */
    static float knobDb (float k)
    {
        k = juce::jlimit (0.0f, 1.0f, k);
        if (k <= 0.0f) return -120.0f;
        static const float lo[5] { -60.0f, -55.14f, -50.29f, -45.43f, -40.57f };    // 0, .05, .1, .15, .2
        if (k < 0.2f)  { const float x = k / 0.05f; const int i = juce::jmin (3, (int) x); return lo[i] + (lo[i + 1] - lo[i]) * (x - (float) i); }
        if (k < 0.25f) return -40.57f + (k - 0.2f) / 0.05f * 4.57f;
        return -36.0f + (k - 0.25f) / 0.05f * 2.4f;
    }

    void prepare (double sr, int maxBlock, int numCh) override
    {
        Module::prepare (sr, maxBlock, numCh);
        reset();
    }

    void reset() override
    {
        gf = gs = 0.0f;
        for (auto& d : dc) d = {};
    }

    void process (juce::AudioBuffer<float>& buffer) override
    {
        const bool blackface = rev->load() > 0.5f;
        const int ri = juce::jlimit (0, 4, (int) std::lround (ratio->load()));
        const Curve c = blackface ? v.revE[ri] : v.revA[ri];
        const float slope = 1.0f - 1.0f / c.ratio;
        const float halfK = 0.5f * juce::jmax (0.05f, c.kneeDb);

        const float inDb = knobDb (in->load() * 0.01f), outDb = knobDb (out->load() * 0.01f);
        const float gIn = juce::Decibels::decibelsToGain (inDb, -120.0f);
        const float gOutLine = juce::Decibels::decibelsToGain (c.gainDb + 24.0f);   // amp gain to line level (fit was made at output -24 dB)
        const float gOut = juce::Decibels::decibelsToGain (outDb, -120.0f);         // output attenuator

        auto tc = [this] (float sec) { return 1.0f - std::exp (-1.0f / (float) (sec * sampleRate)); };
        auto knobTime = [] (const float* t, float k)                                // 1..7, log interpolation through 1/4/7
        {
            k = juce::jlimit (1.0f, 7.0f, k);
            const float a = k <= 4.0f ? t[0] : t[1], b = k <= 4.0f ? t[1] : t[2], f = (k <= 4.0f ? k - 1.0f : k - 4.0f) / 3.0f;
            return std::exp (std::log (a) + (std::log (b) - std::log (a)) * f);
        };
        const float aF = tc (knobTime (blackface ? v.attE : v.attA, att->load()));
        const float rF = tc (knobTime (blackface ? v.relE : v.relA, rel->load()));
        const float share = blackface ? v.slowShareE : v.slowShareA;
        const float aS = tc (blackface ? v.slowAttE : v.slowAttA), rS = tc (blackface ? v.slowRelE : v.slowRelA);
        const float dm = (ri == 4 ? v.allDistMul : 1.0f) * (blackface ? v.distMulE : 1.0f);
        const float wet = juce::jlimit (0.0f, 1.0f, mix->load() * 0.01f);
        const float dcR = (float) std::exp (-juce::MathConstants<double>::twoPi * 5.0 / sampleRate);

        const int n = buffer.getNumSamples(), nch = juce::jmin (2, buffer.getNumChannels());
        float* ch[2] { buffer.getWritePointer (0), nch > 1 ? buffer.getWritePointer (1) : nullptr };
        float grMin = 0.0f;

        for (int i = 0; i < n; ++i)
        {
            // stereo-linked detector on the input-gained signal (peak, dB)
            float pk = 0.0f;
            for (int k = 0; k < nch; ++k) pk = juce::jmax (pk, std::abs (ch[k][i] * gIn));
            const float lv = 20.0f * std::log10 (pk + 1.0e-9f);
            const float d = lv - c.thrDb;
            const float grT = d <= -halfK ? 0.0f : (d >= halfK ? -slope * d : -slope * (d + halfK) * (d + halfK) / (4.0f * halfK));
            const float tf = (1.0f - share) * grT, ts = share * grT;   // fast + slow (program dependent) paths
            gf += (tf - gf) * (tf < gf ? aF : rF);
            gs += (ts - gs) * (ts < gs ? aS : rS);
            const float grDb = gf + gs;
            grMin = juce::jmin (grMin, grDb);
            const float g = juce::Decibels::decibelsToGain (grDb);
            const float fet = 1.0f - g;
            const float k2 = (v.h2 + v.h2Fet * fet) * dm, k3 = (v.h3 + v.h3Fet * fet) * dm;

            for (int k = 0; k < nch; ++k)
            {
                const float dry = ch[k][i];
                float s = dry * gIn * gOutLine * g;                // line-level signal after the FET
                s = s + k2 * s * s + k3 * s * s * s;               // amp + FET distortion
                auto& z = dc[k];                                   // remove the DC the even term creates
                const float y = s - z.x1 + dcR * z.y1; z.x1 = s; z.y1 = y;
                ch[k][i] = dry + (y * gOut - dry) * wet;
            }
        }
        meterGR.store (grMin);
        measureOutput (buffer);
    }

private:
    std::atomic<float>* rev = nullptr; std::atomic<float>* in = nullptr; std::atomic<float>* out = nullptr;
    std::atomic<float>* att = nullptr; std::atomic<float>* rel = nullptr; std::atomic<float>* ratio = nullptr;
    std::atomic<float>* mix = nullptr;
    float gf = 0.0f, gs = 0.0f;
    struct Dc { float x1 = 0.0f, y1 = 0.0f; } dc[2];
};
} // namespace sm
