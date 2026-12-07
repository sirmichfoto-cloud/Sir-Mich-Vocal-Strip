#pragma once
#include "ModuleBase.h"
#include "EqModule.h"     // MatchedBiquad
#include "SaturnData.h"
#include "BinaryData.h"
#include <cmath>
#include <cstring>
#include <vector>

namespace sm
{
/** Saturator fitted to FabFilter Saturn 2 (single band).

    Every measured style turned out to be a static (memoryless) curve followed by a fixed EQ, with Drive acting
    as an input gain into one master curve plus a level-dependent make-up (no hidden dynamics, verified with
    level bursts). So: y = Q * ( B(d) * F( A(d) * x ) ), F = measured master curve (separate for + and -,
    so even harmonics and asymmetry are kept), Q = measured post-EQ (min-phase FIR), then the Saturn tone stack
    (Bass / Mid / Treble / Presence, +/-24 dB, measured shelves) and mix / output.
    The curve runs 4x oversampled (Saturn is alias-free in the measurements). Foldback: sine fold. */
class Saturator : public Module
{
public:
    static constexpr int kFoldback = satNStyles;      // last GUI entry

    explicit Saturator (juce::AudioProcessorValueTreeState& s) : Module (s, "saturator")
    {
        style = p ("style"); drive = p ("drive"); bass = p ("bass"); mid = p ("mid"); treble = p ("treble");
        pres = p ("presence"); mix = p ("mix"); out = p ("out");
    }

    void prepare (double sr, int maxBlock, int numCh) override
    {
        Module::prepare (sr, maxBlock, numCh);
        const float* src = reinterpret_cast<const float*> (BinaryData::saturn_tables_bin);
        tab.assign (src, src + (size_t) satNStyles * (4 * satNP + satNQ));
        for (int k = 0; k < satNP; ++k) lgrid[k] = std::log (1.0e-4) + (std::log (1.0) - std::log (1.0e-4)) * k / (satNP - 1);
        // 4x oversampling FIR (windowed sinc, cut-off 0.45 * fs)
        const int N = kOsTaps; const double fc = 0.45 / 4.0;
        double sum = 0.0;
        for (int i = 0; i < N; ++i)
        {
            const double t = i - (N - 1) * 0.5;
            const double sinc = t == 0.0 ? 2.0 * fc : std::sin (2.0 * juce::MathConstants<double>::pi * fc * t) / (juce::MathConstants<double>::pi * t);
            const double w = 0.42 - 0.5 * std::cos (2.0 * juce::MathConstants<double>::pi * i / (N - 1)) + 0.08 * std::cos (4.0 * juce::MathConstants<double>::pi * i / (N - 1));
            os[i] = (float) (sinc * w); sum += os[i];
        }
        for (auto& v : os) v = (float) (v / sum);
        // Q FIR is defined at 48 kHz; at other rates it is resampled on the fly by index scaling (fine for these smooth EQs)
        dcA = (float) std::exp (-2.0 * juce::MathConstants<double>::pi * 8.0 / sr);
        toneKey = 1e9f;
        reset();
    }

    void reset() override
    {
        for (auto& c : ch) { std::fill (std::begin (c.up), std::end (c.up), 0.0f); std::fill (std::begin (c.dn), std::end (c.dn), 0.0f);
                             std::fill (std::begin (c.q), std::end (c.q), 0.0f); c.qp = c.up_p = c.dn_p = 0; std::fill (std::begin (c.dl), std::end (c.dl), 0.0f); c.dp = 0; c.dcx = c.dcy = 0.0f; }
        for (auto& b : tone) for (auto& f : b) f.reset();
    }

    int getLatencySamples() const override { return kOsTaps / 4; }

    void process (juce::AudioBuffer<float>& buffer) override
    {
        const int n = buffer.getNumSamples(), nch = juce::jmin (2, buffer.getNumChannels());
        const int si = juce::jlimit (0, satNStyles, (int) std::lround (style->load()));
        const float d = juce::jlimit (0.0f, 100.0f, drive->load());
        float aDb, bDb; int master = 0;
        if (si < satNStyles)
        {
            const float* A = d <= 50.0f ? satA50[si] : satA100[si];
            const float* B = d <= 50.0f ? satB50[si] : satB100[si];
            const float x = d <= 50.0f ? d / 25.0f : (d - 50.0f) / 25.0f; const int k = juce::jmin (1, (int) x); const float fr = x - k;
            aDb = A[k] + (A[k + 1] - A[k]) * fr; bDb = B[k] + (B[k + 1] - B[k]) * fr; master = d <= 50.0f ? 0 : 1;
        }
        else { aDb = 17.2f + 0.45f * (d - 25.0f); bDb = -15.2f; }      // foldback (sine fold)
        const float gA = juce::Decibels::decibelsToGain (aDb, -200.0f), gB = juce::Decibels::decibelsToGain (bDb, -200.0f);
        const float* base = si < satNStyles ? tab.data() + (size_t) si * (4 * satNP + satNQ) : nullptr;
        const float* pos = base ? base + (size_t) master * 2 * satNP : nullptr;
        const float* neg = pos ? pos + satNP : nullptr;
        const float* qf = base ? base + 4 * satNP : nullptr;
        const bool useQ = qf != nullptr && std::abs (qf[0] - 1.0f) + std::abs (qf[1]) > 1.0e-6f;

        const float tb = bass->load(), tm = mid->load(), tt = treble->load(), tp = pres->load();
        if (std::abs (tb - kb) + std::abs (tm - km) + std::abs (tt - kt) + std::abs (tp - kp) > 0.01f) { kb = tb; km = tm; kt = tt; kp = tp; designTone(); }
        const bool toneOn = std::abs (tb) + std::abs (tm) + std::abs (tt) + std::abs (tp) > 0.01f;
        const float wet = juce::jlimit (0.0f, 1.0f, mix->load() * 0.01f);
        const float og = juce::Decibels::decibelsToGain (out->load());
        const double qStep = 48000.0 / sampleRate;

        for (int c = 0; c < nch; ++c)
        {
            float* x = buffer.getWritePointer (c);
            Ch& S = ch[c];
            for (int i = 0; i < n; ++i)
            {
                const float dry = x[i];
                // upsample 4x (zero-stuff + FIR, gain 4), shape, filter, decimate
                float acc = 0.0f;
                for (int ph = 0; ph < 4; ++ph)
                {
                    S.up[S.up_p] = ph == 0 ? 4.0f * dry : 0.0f;
                    S.up[S.up_p + kOsTaps] = S.up[S.up_p];
                    const float* h = S.up + S.up_p + 1;
                    float u = 0.0f;
                    for (int k = 0; k < kOsTaps; ++k) u += os[k] * h[kOsTaps - 1 - k];
                    S.up_p = (S.up_p + 1) % kOsTaps;
                    const float y = gB * shape (gA * u, pos, neg);
                    S.dn[S.dn_p] = y; S.dn[S.dn_p + kOsTaps] = y;
                    S.dn_p = (S.dn_p + 1) % kOsTaps;
                    if (ph == 3) { const float* g = S.dn + S.dn_p; for (int k = 0; k < kOsTaps; ++k) acc += os[k] * g[kOsTaps - 1 - k]; }
                }
                float y = acc;
                // DC blocker (Saturn output is DC-free)
                const float dc = dcA * (S.dcy + y - S.dcx); S.dcx = y; S.dcy = dc; y = dc;
                if (useQ)
                {
                    S.q[S.qp] = y; S.q[S.qp + kQLen] = y;
                    const float* g = S.q + S.qp + 1; float a = 0.0f;
                    for (int k = 0; k < satNQ; ++k)
                    {
                        const double kk = k * qStep; const int k0 = (int) kk;
                        if (k0 >= satNQ - 1) break;
                        const float qv = qf[k0] + (qf[k0 + 1] - qf[k0]) * (float) (kk - k0);
                        a += qv * g[kQLen - 1 - k];
                    }
                    S.qp = (S.qp + 1) % kQLen; y = a * (float) qStep;
                }
                if (toneOn) for (auto& f : tone[c]) y = f.process (y, 0);
                const float dd = S.dl[S.dp]; S.dl[S.dp] = dry; S.dp = (S.dp + 1) & 15;   // dry aligned with the oversampler latency
                x[i] = og * (dd + (y - dd) * wet);
            }
        }
    }

private:
    static constexpr int kOsTaps = 64, kQLen = 1024;
    struct Ch { float dl[16] {}; int dp = 0; float up[2 * kOsTaps] {}, dn[2 * kOsTaps] {}, q[2 * kQLen] {}; int up_p = 0, dn_p = 0, qp = 0; float dcx = 0, dcy = 0; };

    float shape (float u, const float* pos, const float* neg) const
    {
        if (pos == nullptr) return std::sin (u);
        const float m = std::abs (u);
        const float* t = u >= 0.0f ? pos : neg;
        if (m <= 1.0e-4f) return t[0] * (m * 1.0e4f);
        if (m >= 1.0f)
        {
            const float sl = (t[satNP - 1] - t[satNP - 2]) / (1.0f - std::exp (lgrid[satNP - 2]));
            return t[satNP - 1] + sl * (m - 1.0f);
        }
        const float xi = (std::log (m) - lgrid[0]) / (lgrid[1] - lgrid[0]);
        const int k = juce::jlimit (0, satNP - 2, (int) xi); const float fr = xi - k;
        return t[k] + (t[k + 1] - t[k]) * fr;
    }

    void designTone()
    {
        const float g[4] { kb, km, kt, kp };
        for (int b = 0; b < 4; ++b)
        {
            const SatTone& T = satTone[b];
            const bool boost = g[b] >= 0.0f;
            const double fc = boost ? T.fcB : T.fcC, full = boost ? T.gB : T.gC, q = boost ? T.qB : T.qC;
            const double gDb = full * std::abs (g[b]) / 24.0;
            const double A = std::pow (10.0, gDb / 40.0), sA = std::sqrt (A);
            double num[3], den[3];
            if (T.kind == 0) { num[0] = 1; num[1] = A / q; num[2] = 1; den[0] = 1; den[1] = 1 / (A * q); den[2] = 1; }
            else if (T.kind == 1) { num[0] = A; num[1] = A * sA / q; num[2] = A * A; den[0] = A; den[1] = sA / q; den[2] = 1; }
            else { num[0] = A * A; num[1] = A * sA / q; num[2] = A; den[0] = 1; den[1] = sA / q; den[2] = A; }
            for (int c = 0; c < 2; ++c) tone[c][b].design (num, den, juce::jmin (fc, 0.45 * sampleRate), sampleRate);
        }
    }

    std::atomic<float> *style, *drive, *bass, *mid, *treble, *pres, *mix, *out;
    std::vector<float> tab;
    float lgrid[satNP] {};
    float os[kOsTaps] {};
    Ch ch[2];
    MatchedBiquad tone[2][4];
    float dcA = 0.999f, toneKey = 1e9f, kb = 1e9f, km = 1e9f, kt = 1e9f, kp = 1e9f;
};
} // namespace sm
