#pragma once
#include "ModuleBase.h"
#include <juce_dsp/juce_dsp.h>

namespace sm
{
/** Neve 1073-style mic/line preamp.
    Signal path (as in the hardware): gain switch -> two class-A stages (BA283) with coupling capacitors ->
    output stage / output transformer (limit + hysteresis), then the 3rd-order (18 dB/oct) HPF and output trim.
    Non-linear parts run 4x oversampled.

    All voicing constants live in `Voicing`; current values are fitted to the UADx Neve 1073. */
class Neve1073 : public Module
{
public:
    /** Voicing fitted to measurements of the UADx Neve 1073 (Measure/out/uad1073, analysis in Measure/analysis).
        Levels are in digital full scale (1.0 = 0 dBFS); the hardware clips around +11.7 dBFS at the output. */
    struct Voicing
    {
        // Small-signal gain (dB) per switch position, measured. Mic: -80..-20, Line: -20..+10.
        float micGainDb[13]  { 77.4f, 72.4f, 67.4f, 62.4f, 57.4f, 52.4f, 47.38f, 42.39f, 37.04f, 31.82f, 26.85f, 22.42f, 17.03f };
        float lineGainDb[7]  { 19.86f, 14.96f, 9.87f, 4.93f, -0.04f, -4.92f, -10.21f };

        // Class-A stage 1 (positive swing) and stage 2 (other polarity) with coupling capacitors in between.
        float st1Limit = 45.88f, st1Knee = 21.824f;
        float st2Limit = 2.9414f, st2Knee = 3.7046f, st2Scale = 0.2f;
        float couplingHz = 1.74f;
        // Output stage: base conduction charges the coupling cap above clampLevel (bias shift -> the
        // asymmetric, pulse-like overload of the real unit), then asymmetric limits.
        float clampLevel = 4.592f, clampAttack = 0.0016f /* per sample @192 kHz */, clampReleaseHz = 3.5725f;
        float outLimitPos = 4.2232f, outKneePos = 8.9036f;
        float outLimitNeg = 3.4307f, outKneeNeg = 10.3845f;
        // Output transformer LF corner (after the limiter -> tilt on overloaded LF square waves).
        float outXfmrHz = 10.0f;
        // Output transformer hysteresis: low-level odd harmonics (~ -81 dBFS H3), unity small-signal gain.
        float hystAmount = 0.0139f, hystWidth = 0.0151f;
        // Input transformer core saturation (low frequencies, input-referred).
        float inXfmrFluxHz = 40.0f, inXfmrSat = 3.11f;
        // HPF (in the EQ section): 1st-order f1 + 2nd-order f2/Q per position (50/80/160/300), fitted.
        float hpf1Hz[4] { 43.12f, 104.99f, 204.65f, 427.44f };
        float hpf2Hz[4] { 40.29f, 68.69f, 145.77f, 306.88f };
        float hpf2Q [4] { 1.10f, 1.28f, 1.31f, 1.36f };
        // Coloration of the EQ section being in circuit (EQL IN): broad presence lift, HF droop.
        float eqlBellHz = 4052.4f, eqlBellDb = 0.81f, eqlBellQ = 0.2f;
        float eqlShelfHz = 12079.2f, eqlShelfDb = -2.94f, eqlShelfQ = 0.533f;
    };

    explicit Neve1073 (juce::AudioProcessorValueTreeState& s) : Module (s, "preamp")
    {
        src = p ("src"); gmic = p ("gmic"); gline = p ("gline");
        hpf = p ("hpf"); phase = p ("phase"); out = p ("out");
    }

    Voicing v;

    void prepare (double sr, int maxBlock, int numCh) override
    {
        Module::prepare (sr, maxBlock, numCh);
        const int nch = juce::jlimit (1, 2, numCh);

        os = std::make_unique<juce::dsp::Oversampling<float>> ((size_t) nch, kOsOrder,
                juce::dsp::Oversampling<float>::filterHalfBandFIREquiripple, true, true);   // linear phase
        os->initProcessing ((size_t) maxBlock);

        const double osr = sr * (double) (1 << kOsOrder);
        for (auto& c : chans) c.prepare (osr, v);
        for (auto& f : inFlux) { f.set (sr, v.inXfmrFluxHz); f.reset(); }

        juce::dsp::ProcessSpec mono { sr, (juce::uint32) maxBlock, 1 };
        for (int c = 0; c < 2; ++c) { hp1[c].prepare (mono); hp2[c].prepare (mono); eqBell[c].prepare (mono); eqShelf[c].prepare (mono); }
        {
            auto b = juce::dsp::IIR::Coefficients<float>::makePeakFilter (sr, v.eqlBellHz, v.eqlBellQ, juce::Decibels::decibelsToGain (v.eqlBellDb));
            auto h = juce::dsp::IIR::Coefficients<float>::makeHighShelf (sr, juce::jmin ((double) v.eqlShelfHz, sr * 0.45), v.eqlShelfQ, juce::Decibels::decibelsToGain (v.eqlShelfDb));
            for (int c = 0; c < 2; ++c) { *eqBell[c].coefficients = *b; *eqShelf[c].coefficients = *h; }
        }
        clampAtk = 1.0f - (float) std::pow (1.0 - (double) v.clampAttack, 192000.0 / osr);
        clampRel = (float) std::exp (-juce::MathConstants<double>::twoPi * v.clampReleaseHz / osr);
        lastHpf = -1;

        drive.reset (sr, 0.05);
        outGain.reset (sr, 0.05);
        reset();
    }

    void reset() override
    {
        if (os) os->reset();
        for (auto& c : chans) c.reset();
        for (auto& f : inFlux) f.reset();
        for (int c = 0; c < 2; ++c) { hp1[c].reset(); hp2[c].reset(); eqBell[c].reset(); eqShelf[c].reset(); }
    }

    int getLatencySamples() const override { return os ? (int) std::lround (os->getLatencyInSamples()) : 0; }

    void process (juce::AudioBuffer<float>& buffer) override
    {
        const int n   = buffer.getNumSamples();
        const int nch = juce::jmin (buffer.getNumChannels(), 2);
        if (n == 0 || nch == 0 || os == nullptr) return;

        // ---- parameters
        const bool line = src->load() > 0.5f;
        const int step  = line ? juce::jlimit (0, 6,  (int) std::lround (gline->load()))
                               : juce::jlimit (0, 12, (int) std::lround (gmic->load()));
        const float gainDb = (line ? v.lineGainDb[step] : v.micGainDb[step]);

        drive.setTargetValue (juce::Decibels::decibelsToGain (gainDb));
        const float sign = phase->load() > 0.5f ? -1.0f : 1.0f;
        outGain.setTargetValue (sign * juce::Decibels::decibelsToGain (out->load()));

        updateHpf (hpf->load());

        // ---- input transformer (LF core saturation) + gain switch (base rate)
        const float k = v.inXfmrSat;
        for (int i = 0; i < n; ++i)
        {
            const float g = drive.getNextValue();
            for (int c = 0; c < nch; ++c)
            {
                float& x = buffer.getWritePointer (c)[i];
                const float f = inFlux[c].process (x);
                x = (x + (std::tanh (k * f) / k - f)) * g;
            }
        }

        // ---- non-linear core (oversampled)
        juce::dsp::AudioBlock<float> block (buffer.getArrayOfWritePointers(), (size_t) nch, (size_t) n);
        auto up = os->processSamplesUp (block);

        const float hC = v.hystAmount, hE = v.hystWidth;
        const float g2 = v.st2Scale, inv2 = 1.0f / v.st2Scale;

        for (size_t c = 0; c < up.getNumChannels(); ++c)
        {
            auto& st = chans[c];
            float* x = up.getChannelPointer (c);
            for (size_t i = 0; i < up.getNumSamples(); ++i)
            {
                float s = x[i];
                s = s >= 0.0f ? knee (s, v.st1Limit, v.st1Knee) : s;           // stage 1
                s = st.cpl1.process (s);
                float t = s * g2;                                               // stage 2
                t = t <= 0.0f ? knee (t, v.st2Limit, v.st2Knee) : t;
                s = st.cpl2.process (t) * inv2;
                float y = s - st.bias;                                          // output stage: cap charging
                if (y > v.clampLevel) st.bias += clampAtk * (y - v.clampLevel);
                st.bias *= clampRel;
                y = s - st.bias;
                y = y >= 0.0f ? knee (y, v.outLimitPos, v.outKneePos) : knee (y, v.outLimitNeg, v.outKneeNeg);
                y = st.dc.process (y);                                          // output transformer LF
                const float u = y / hE;                                         // hysteresis
                x[i] = y - hC * hE * u * u * u / std::pow (1.0f + u * u, 1.5f);
            }
        }

        os->processSamplesDown (block);

        // ---- HPF (18 dB/oct) + output trim
        for (int c = 0; c < nch; ++c)
        {
            auto* x = buffer.getWritePointer (c);
            if (lastHpf > 0)   // HPF lives in the EQ section -> EQ path coloration only when it is engaged
                for (int i = 0; i < n; ++i)
                    x[i] = eqShelf[c].processSample (eqBell[c].processSample (hp2[c].processSample (hp1[c].processSample (x[i]))));
        }
        for (int i = 0; i < n; ++i)
        {
            const float g = outGain.getNextValue();
            for (int c = 0; c < nch; ++c) buffer.getWritePointer (c)[i] *= g;
        }

        measureOutput (buffer);
        meterGR.store (0.0f);
    }

private:
    static constexpr size_t kOsOrder = 2;   // 4x

    struct OnePoleLP
    {
        float a = 1.0f, z = 0.0f;
        void set (double fs, double fc) { a = (float) (1.0 - std::exp (-juce::MathConstants<double>::twoPi * fc / fs)); }
        float process (float x) { z += a * (x - z); return z; }
        void reset() { z = 0.0f; }
    };

    struct DcBlock
    {
        float r = 0.999f, x1 = 0.0f, y1 = 0.0f;
        void set (double fs, double fc) { r = (float) std::exp (-juce::MathConstants<double>::twoPi * fc / fs); }
        float process (float x) { const float y = x - x1 + r * y1; x1 = x; y1 = y; return y; }
        void reset() { x1 = y1 = 0.0f; }
    };

    /** Smooth limiter x / (1 + |x/P|^n)^(1/n), written so it never overflows for large n. */
    static inline float knee (float x, float P, float n)
    {
        const float r = std::abs (x) / P;
        if (r < 1.0f) return x / std::pow (1.0f + std::pow (r, n), 1.0f / n);
        return std::copysign (P / std::pow (1.0f + std::pow (r, -n), 1.0f / n), x);
    }

    struct Chan
    {
        DcBlock cpl1, cpl2, dc;
        float bias = 0.0f;
        void prepare (double fs, const Voicing& vo)
        {
            cpl1.set (fs, vo.couplingHz); cpl2.set (fs, vo.couplingHz);
            dc.set (fs, vo.outXfmrHz);
        }
        void reset() { cpl1.reset(); cpl2.reset(); dc.reset(); bias = 0.0f; }
    };

    /** Continuous low cut: 0..300 Hz (below 20 Hz = off). The filter shape is interpolated (log-frequency)
        between the four measured 1073 positions 50/80/160/300 Hz (1st-order f1 + 2nd-order f2/Q, as ratios of the label). */
    void updateHpf (float hz)
    {
        const int on = hz >= 20.0f ? 1 : 0;
        if (on == lastHpf && (! on || std::abs (hz - lastHpfHz) < 0.25f)) return;
        const bool engage = on && lastHpf <= 0;
        lastHpf = on; lastHpfHz = hz;
        if (! on) return;
        static const float lab[4] { 50.0f, 80.0f, 160.0f, 300.0f };
        float t = 0.0f; int k = 0;
        if (hz <= lab[0]) { k = 0; t = 0.0f; }
        else if (hz >= lab[3]) { k = 2; t = 1.0f; }
        else { while (hz > lab[k + 1]) ++k; t = std::log (hz / lab[k]) / std::log (lab[k + 1] / lab[k]); }
        auto mix = [&] (const float* a) { return a[k] + (a[k + 1] - a[k]) * t; };
        float r1[4], r2[4];
        for (int i = 0; i < 4; ++i) { r1[i] = v.hpf1Hz[i] / lab[i]; r2[i] = v.hpf2Hz[i] / lab[i]; }
        const float f1 = juce::jlimit (5.0f, 0.45f * (float) sampleRate, hz * mix (r1));
        const float f2 = juce::jlimit (5.0f, 0.45f * (float) sampleRate, hz * mix (r2));
        const float q  = mix (v.hpf2Q);
        auto c1 = juce::dsp::IIR::Coefficients<float>::makeFirstOrderHighPass (sampleRate, f1);
        auto c2 = juce::dsp::IIR::Coefficients<float>::makeHighPass (sampleRate, f2, q);
        for (int c = 0; c < 2; ++c)
        {
            *hp1[c].coefficients = *c1; *hp2[c].coefficients = *c2;
            if (engage) { hp1[c].reset(); hp2[c].reset(); eqBell[c].reset(); eqShelf[c].reset(); }
        }
    }

    std::atomic<float> *src = nullptr, *gmic = nullptr, *gline = nullptr, *hpf = nullptr, *phase = nullptr, *out = nullptr;
    std::unique_ptr<juce::dsp::Oversampling<float>> os;
    Chan chans[2];
    OnePoleLP inFlux[2];
    juce::dsp::IIR::Filter<float> hp1[2], hp2[2], eqBell[2], eqShelf[2];
    float clampAtk = 0.0f, clampRel = 1.0f;
    int lastHpf = -1;
    float lastHpfHz = -1.0f;
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Multiplicative> drive { 1.0f };
    juce::SmoothedValue<float> outGain { 1.0f };
};
} // namespace sm
