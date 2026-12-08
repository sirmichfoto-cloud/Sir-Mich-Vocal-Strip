#pragma once
#include "ModuleBase.h"
#include <array>
#include <cmath>

namespace sm
{
/** Analog-prototype biquad realised with matched poles and a least-squares magnitude-matched
    numerator (Vicanek-style), so curves keep their analog shape up to Nyquist (no bilinear cramping). */
struct MatchedBiquad
{
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
    float z1[2] {}, z2[2] {};

    void setIdentity() { b0 = 1; b1 = b2 = a1 = a2 = 0; }
    void reset() { z1[0] = z1[1] = z2[0] = z2[1] = 0.0f; }

    /** num/den: coefficients of s^2, s, 1 with s normalised to wc = 2*pi*fc. */
    void design (const double num[3], const double den[3], double fc, double fs)
    {
        const double pi = 3.14159265358979323846;
        const double wc = 2.0 * pi * fc;
        const double wn = wc * std::sqrt (den[2] / den[0]);
        const double zeta = den[1] / (2.0 * std::sqrt (den[2] * den[0]));
        const double w = wn / fs;
        a1 = zeta <= 1.0 ? -2.0 * std::exp (-zeta * w) * std::cos (std::sqrt (1.0 - zeta * zeta) * w)
                         : -2.0 * std::exp (-zeta * w) * std::cosh (std::sqrt (zeta * zeta - 1.0) * w);
        a2 = std::exp (-2.0 * zeta * w);

        auto H2 = [&] (double f)
        {
            const double x = 2.0 * pi * f / wc;   // s = j x
            const double nr = num[2] - num[0] * x * x, ni = num[1] * x;
            const double dr = den[2] - den[0] * x * x, di = den[1] * x;
            return (nr * nr + ni * ni) / (dr * dr + di * di);
        };

        // least squares on |B|^2 = B0*ph0 + B1*ph1 + B2*ph2, relative error weighting
        double M[3][3] {}, v[3] {};
        const int n = 24;
        const double fLo = 20.0, fHi = 0.49 * fs;
        for (int k = 0; k < n; ++k)
        {
            const double f = fLo * std::pow (fHi / fLo, (double) k / (n - 1));
            const double om = 2.0 * pi * f / fs, s2 = std::sin (om * 0.5) * std::sin (om * 0.5);
            const double ph[3] { 1.0 - s2, s2, 4.0 * (1.0 - s2) * s2 };
            const double aden = (1 + a1 + a2) * (1 + a1 + a2) * ph[0] + (1 - a1 + a2) * (1 - a1 + a2) * ph[1] - 4.0 * a2 * ph[2];
            const double T = std::max (1e-30, H2 (f) * aden);
            double r[3]; for (int i = 0; i < 3; ++i) r[i] = ph[i] / T;
            for (int i = 0; i < 3; ++i) { v[i] += r[i]; for (int j = 0; j < 3; ++j) M[i][j] += r[i] * r[j]; }
        }
        double B[3];
        solve3 (M, v, B);
        const double sB0 = std::sqrt (std::max (B[0], 0.0)), sB1 = std::sqrt (std::max (B[1], 0.0));
        const double W = 0.5 * (sB0 + sB1);
        b0 = 0.5 * (W + std::sqrt (std::max (W * W + B[2], 0.0)));
        b1 = 0.5 * (sB0 - sB1);
        b2 = b0 > 1e-30 ? -B[2] / (4.0 * b0) : 0.0;
    }

    inline float process (float x, int ch)
    {
        const double y = b0 * x + z1[ch];
        z1[ch] = (float) (b1 * x - a1 * y + z2[ch]);
        z2[ch] = (float) (b2 * x - a2 * y);
        return (float) y;
    }

private:
    static void solve3 (double M[3][3], const double v[3], double out[3])
    {
        double a[3][4];
        for (int i = 0; i < 3; ++i) { for (int j = 0; j < 3; ++j) a[i][j] = M[i][j]; a[i][3] = v[i]; }
        for (int c = 0; c < 3; ++c)
        {
            int p = c; for (int r = c + 1; r < 3; ++r) if (std::abs (a[r][c]) > std::abs (a[p][c])) p = r;
            for (int j = 0; j < 4; ++j) std::swap (a[c][j], a[p][j]);
            const double d = std::abs (a[c][c]) < 1e-300 ? 1e-300 : a[c][c];
            for (int r = 0; r < 3; ++r) if (r != c) { const double f = a[r][c] / d; for (int j = c; j < 4; ++j) a[r][j] -= f * a[c][j]; }
        }
        for (int i = 0; i < 3; ++i) out[i] = a[i][3] / (std::abs (a[i][i]) < 1e-300 ? 1e-300 : a[i][i]);
    }
};

/** EQ module: SSL E (fitted to UADx SSL E Channel Strip, Brown and Black EQ types) / Pultec EQP-1A. */
class EqModule : public Module
{
public:
    explicit EqModule (juce::AudioProcessorValueTreeState& s) : Module (s, "eq")
    {
        const char* ids[] { "type", "shpf", "slpf", "shff", "shfg", "shmf", "shmg", "slmf", "slmg", "slff", "slfg", "shmq", "slmq", "shfb", "slfb",
                            "plf", "plb", "pla", "phf", "phb", "pbw", "pas", "pha", "pin", "sslt" };
        for (int i = 0; i < kNumP; ++i) prm[i] = p (ids[i]);
    }

    void prepare (double sr, int maxBlock, int numCh) override { Module::prepare (sr, maxBlock, numCh); dirty = true; reset(); }
    void reset() override { for (auto& b : st) b.reset(); for (auto& b : pl) b.reset(); }

    void process (juce::AudioBuffer<float>& buffer) override
    {
        bool changed = dirty;
        for (int i = 0; i < kNumP; ++i) { const float x = prm[i]->load(); if (x != last[i]) { last[i] = x; changed = true; } }
        if (changed) { design(); dirty = false; }

        const int n = buffer.getNumSamples(), nch = juce::jmin (2, buffer.getNumChannels());
        for (int c = 0; c < nch; ++c)
        {
            float* d = buffer.getWritePointer (c);
            for (int i = 0; i < n; ++i)
            {
                float x = d[i];
                if (pultecLF)   // Pultec LF boost and atten act as parallel branches of one passive network
                {
                    const float yb = lfBoostOn ? pl[0].process (x, c) : x, ya = lfAttenOn ? pl[1].process (x, c) : x;
                    x = yb + ya - x;
                }
                for (int k = 0; k < nActive; ++k) x = st[(size_t) active[k]].process (x, c);
                d[i] = x * outGain;
            }
        }
        measureOutput (buffer);
        meterGR.store (0.0f);
    }

private:
    enum { kNumP = 25 };
    std::atomic<float>* prm[kNumP] {};
    float last[kNumP] {};
    bool dirty = true;
    std::array<MatchedBiquad, 8> st;
    std::array<MatchedBiquad, 2> pl;          // Pultec LF boost / atten branches
    bool pultecLF = false, lfBoostOn = false, lfAttenOn = false;
    int active[8] {}, nActive = 0;
    float outGain = 1.0f;

    float v (int i) const { return last[i]; }

    static double lerpLog (double x, const double* xs, const double* ys, int n)   // piecewise linear in log(x)
    {
        if (x <= xs[0]) return ys[0];
        if (x >= xs[n - 1]) return ys[n - 1];
        int i = 0; while (i < n - 2 && x > xs[i + 1]) ++i;
        const double t = (std::log (x) - std::log (xs[i])) / (std::log (xs[i + 1]) - std::log (xs[i]));
        return ys[i] + (ys[i + 1] - ys[i]) * t;
    }

    // analog prototypes (s normalised): peak, low shelf, high shelf, 2nd-order HP/LP
    void setPeak (MatchedBiquad& b, double fc, double g, double q)
    {
        const double A = std::pow (10.0, g / 40.0);
        const double num[3] { 1.0, A / q, 1.0 }, den[3] { 1.0, 1.0 / (A * q), 1.0 };
        b.design (num, den, fc, sampleRate);
    }
    void setLowShelf (MatchedBiquad& b, double fc, double g, double q)
    {
        const double A = std::pow (10.0, g / 40.0), r = std::sqrt (A);
        const double num[3] { A, A * r / q, A * A }, den[3] { A, r / q, 1.0 };
        b.design (num, den, fc, sampleRate);
    }
    void setHighShelf (MatchedBiquad& b, double fc, double g, double q)
    {
        const double A = std::pow (10.0, g / 40.0), r = std::sqrt (A);
        const double num[3] { A * A, A * r / q, A }, den[3] { 1.0, r / q, A };
        b.design (num, den, fc, sampleRate);
    }
    /** 1st-order shelves (SSL Black): analog H(s) = (b1 s + b0) / (s + a0), s normalised to fc, bilinear with pre-warping at fc. */
    void setShelf1 (MatchedBiquad& bq, bool high, double fc, double g)
    {
        fc = juce::jlimit (5.0, 0.45 * sampleRate, fc);
        const double A = std::pow (10.0, g / 20.0), r = std::sqrt (A), K = 1.0 / std::tan (3.14159265358979323846 * fc / sampleRate);
        const double b1 = high ? A : 1.0, b0 = high ? r : r, a0 = high ? r : 1.0 / r;   // hs: (A s + r)/(s + r)   ls: (s + r)/(s + 1/r)
        const double A0 = K + a0;
        bq.b0 = (b1 * K + b0) / A0; bq.b1 = (b0 - b1 * K) / A0; bq.b2 = 0.0; bq.a1 = (a0 - K) / A0; bq.a2 = 0.0;
    }
    // 2nd-order HP / LP: bilinear with pre-warping (exact at fc; these sit far from Nyquist or roll off anyway)
    void setRBJ (MatchedBiquad& bq, bool hp, double fc, double q, double gainDb = 0.0)
    {
        fc = juce::jlimit (5.0, 0.45 * sampleRate, fc);
        const double w = 2.0 * 3.14159265358979323846 * fc / sampleRate, cw = std::cos (w), al = std::sin (w) / (2.0 * q), a0 = 1.0 + al;
        const double k = std::pow (10.0, gainDb / 20.0);
        if (hp) { bq.b0 = k * (1 + cw) / 2 / a0; bq.b1 = -k * (1 + cw) / a0; bq.b2 = bq.b0; }
        else    { bq.b0 = k * (1 - cw) / 2 / a0; bq.b1 =  k * (1 - cw) / a0; bq.b2 = bq.b0; }
        bq.a1 = -2 * cw / a0; bq.a2 = (1 - al) / a0;
    }
    void setHP (MatchedBiquad& b, double fc, double q, double gainDb = 0.0) { setRBJ (b, true, fc, q, gainDb); }
    void setLP (MatchedBiquad& b, double fc, double q)       // magnitude-matched: keeps the analog top end (no bilinear cramping)
    {
        const double num[3] { 0.0, 0.0, 1.0 }, den[3] { 1.0, 1.0 / q, 1.0 };
        b.design (num, den, fc, sampleRate);
    }

    void design()
    {
        nActive = 0; outGain = 1.0f; pultecLF = lfBoostOn = lfAttenOn = false;
        if (v (0) < 0.5f) designSSL(); else designPultec();
        for (int k = nActive; k < 8; ++k) st[(size_t) k].reset();
    }

    /* ---------------- SSL E (UADx "Brown" E-series EQ, measured) ---------------- */
    void designSSL()
    {
        int k = 0;
        auto add = [&] () -> MatchedBiquad& { active[nActive++] = k; return st[(size_t) k++]; };

        // channel path: 2nd-order high-pass around 18.5 Hz (console coupling)
        setHP (add(), 18.49, 0.666);

        // HPF (12 dB/oct, Q 0.76, plus the passive insertion loss of the filter network)
        const double hpf = v (1);
        if (hpf > 17.0 && v (24) > 0.5)
        {   // Black: 18 dB/oct (2nd-order Q 0.9 + 1st-order), fitted to UADx EQ Type Black
            static const double lab[4] { 30.0, 120.0, 250.0, 350.0 }, fc[4] { 27.3, 118.5, 212.6, 408.0 }, kk[4] { 0.07, 0.74, 0.79, 0.87 };
            const double f = lerpLog (juce::jmax (hpf, 30.0), lab, fc, 4) * (hpf < 30.0 ? hpf / 30.0 : 1.0);
            setHP (add(), f, 0.9);
            auto& b = add(); const double K = std::tan (3.14159265358979323846 * juce::jlimit (1.0, 0.45 * sampleRate, f * lerpLog (juce::jmax (hpf, 30.0), lab, kk, 4)) / sampleRate);
            b.b0 = 1.0 / (1.0 + K); b.b1 = -b.b0; b.b2 = 0.0; b.a1 = (K - 1.0) / (1.0 + K); b.a2 = 0.0;
        }
        else if (hpf > 17.0)
        {
            static const double lab[5] { 16.0, 30.0, 120.0, 250.0, 350.0 }, fc[5] { 9.0, 16.87, 84.98, 154.5, 303.77 }, off[5] { 0.0, -0.07, -0.37, -0.68, -1.34 };
            setHP (add(), lerpLog (hpf, lab, fc, 5), 0.76, lerpLog (hpf, lab, off, 5));
        }
        // LPF (12 dB/oct, Q 0.72)
        const double lpf = v (2);
        if (lpf < 21500.0)
        {
            static const double lab[5] { 3000.0, 3750.0, 5000.0, 11200.0, 22000.0 }, fc[5] { 3197.0, 4282.0, 6487.0, 13449.0, 26400.0 };
            setLP (add(), lerpLog (lpf, lab, fc, 5), 0.72);
        }

        auto gainLaw = [] (double label, double gMax, double p) { const double u = std::abs (label) / 15.0; return (label < 0 ? -1.0 : 1.0) * gMax * std::pow (u, p); };
        auto uOf = [] (double label) { return juce::jmax (0.02, std::abs (label) / 15.0); };

        if (v (24) > 0.5) { designSSLBlack (add); return; }

        // LF band
        const double lfg = v (10);
        if (std::abs (lfg) > 0.01)
        {
            const double f = v (9), u = uOf (lfg);
            if (v (14) > 0.5)  // bell
                setPeak (add(), 0.692 * f, gainLaw (lfg, 14.51, 1.40), 0.34 * std::pow (u, -0.43));
            else
            {
                static const double lab[3] { 30.0, 200.0, 450.0 }, rat[3] { 2.503, 1.3955, 1.7947 };
                setLowShelf (add(), f * lerpLog (f, lab, rat, 3) * std::pow (u, 0.42), gainLaw (lfg, 14.46, 1.37), 0.46 * std::pow (u, -0.12));
            }
        }
        // mids: Q map from the panel value (0.5 .. 3) to the fitted analog Q at full gain
        static const double qLab[3] { 0.5, 1.5, 3.0 }, qVal[3] { 0.19, 0.445, 1.345 };
        auto qOf = [] (double q) { const double lq = std::log (juce::jlimit (0.5, 3.0, q));
                                   const double ls[3] { std::log (0.5), std::log (1.5), std::log (3.0) }, lv[3] { std::log (0.19), std::log (0.445), std::log (1.345) };
                                   const int i = lq <= ls[1] ? 0 : 1; const double t = (lq - ls[i]) / (ls[i + 1] - ls[i]);
                                   return std::exp (lv[i] + (lv[i + 1] - lv[i]) * t); };
        juce::ignoreUnused (qLab, qVal);

        const double lmg = v (8);
        if (std::abs (lmg) > 0.01)
        {
            static const double lab[3] { 200.0, 1000.0, 2500.0 }, rat[3] { 1.019, 0.8145, 0.871 };
            const double f = v (7);
            setPeak (add(), f * lerpLog (f, lab, rat, 3), gainLaw (lmg, 14.5, 1.40), qOf (v (12)) * std::pow (uOf (lmg), -0.43));
        }
        const double hmg = v (6);
        if (std::abs (hmg) > 0.01)
        {
            static const double lab[3] { 600.0, 3000.0, 7000.0 }, rat[3] { 1.09, 0.912, 0.951 };
            const double f = v (5);
            setPeak (add(), f * lerpLog (f, lab, rat, 3), gainLaw (hmg, 15.5, 1.45), qOf (v (11)) * std::pow (uOf (hmg), -0.43));
        }
        // HF band
        const double hfg = v (4);
        if (std::abs (hfg) > 0.01)
        {
            const double f = v (3), u = uOf (hfg);
            if (v (13) > 0.5)
                setPeak (add(), 0.7286 * f, gainLaw (hfg, 16.48, 1.40), 0.23 * std::pow (u, -0.43));
            else
            {
                static const double lab[3] { 1500.0, 8000.0, 16000.0 }, rat[3] { 0.298, 0.2255, 0.2555 };
                setHighShelf (add(), f * lerpLog (f, lab, rat, 3) * std::pow (u, -0.35), gainLaw (hfg, 14.11, 1.35), 0.47 * std::pow (u, -0.14));
            }
        }
    }

    /* ---------------- SSL E "Black" (242-style) EQ, fitted to UADx SSL E Channel Strip, EQ Type Black ----------------
       mids: peaks lower/higher than the panel (LMF 200 Hz -> 140 Hz, HMF 7 kHz -> 9.3 kHz), Q-dependent gain (up to 18 dB at
       narrow Q); bells 18-20 dB; shelves are 1st-order. */
    template <typename AddFn>
    void designSSLBlack (AddFn& add)
    {
        auto gainLaw = [] (double label, double gMax, double p) { const double u = std::abs (label) / 15.0; return (label < 0 ? -1.0 : 1.0) * gMax * std::pow (u, p); };
        auto uOf = [] (double label) { return juce::jmax (0.02, std::abs (label) / 15.0); };
        auto qMap = [] (double q, double& qv, double& gm)
        {   // panel Q 0.5 / 1.5 / 3 -> fitted analog Q and max gain
            const double lq = std::log (juce::jlimit (0.5, 3.0, q));
            const double ls[3] { std::log (0.5), std::log (1.5), std::log (3.0) }, lv[3] { std::log (0.18), std::log (0.465), std::log (1.425) }, gv[3] { 14.98, 15.35, 18.12 };
            const int i = lq <= ls[1] ? 0 : 1; const double t = (lq - ls[i]) / (ls[i + 1] - ls[i]);
            qv = std::exp (lv[i] + (lv[i + 1] - lv[i]) * t); gm = gv[i] + (gv[i + 1] - gv[i]) * t;
        };
        const double lfg = v (10);
        if (std::abs (lfg) > 0.01)
        {
            const double f = v (9), u = uOf (lfg);
            if (v (14) > 0.5) setPeak (add(), 0.6715 * f, gainLaw (lfg, 19.97, 1.40), 0.87 * std::pow (u, -0.43));
            else
            {
                static const double lab[3] { 30.0, 200.0, 450.0 }, fc[3] { 124.4, 457.6, 1252.8 };
                setShelf1 (add(), false, lerpLog (f, lab, fc, 3) * std::pow (u, 0.424), gainLaw (lfg, 15.95, 1.33));
            }
        }
        const double lmg = v (8);
        if (std::abs (lmg) > 0.01)
        {
            static const double lab[3] { 200.0, 1000.0, 2500.0 }, rat[3] { 0.699, 0.597, 0.7243 };
            double qv, gm; qMap (v (12), qv, gm);
            const double f = v (7);
            setPeak (add(), f * lerpLog (f, lab, rat, 3), gainLaw (lmg, gm, 1.385), qv * std::pow (uOf (lmg), -0.41));
        }
        const double hmg = v (6);
        if (std::abs (hmg) > 0.01)
        {
            static const double lab[3] { 600.0, 3000.0, 7000.0 }, rat[3] { 1.0757, 0.9089, 1.3252 };
            double qv, gm; qMap (v (11), qv, gm);
            const double f = v (5);
            setPeak (add(), f * lerpLog (f, lab, rat, 3), gainLaw (hmg, gm, 1.385), qv * std::pow (uOf (hmg), -0.41));
        }
        const double hfg = v (4);
        if (std::abs (hfg) > 0.01)
        {
            const double f = v (3), u = uOf (hfg);
            if (v (13) > 0.5) setPeak (add(), 0.8302 * f, gainLaw (hfg, 18.21, 1.40), 0.323 * std::pow (u, -0.43));
            else
            {
                static const double lab[3] { 1500.0, 8000.0, 16000.0 }, fc[3] { 414.9, 1970.6, 5280.5 };
                setShelf1 (add(), true, lerpLog (f, lab, fc, 3) * std::pow (u, -0.34), gainLaw (hfg, 14.7, 1.29));
            }
        }
    }

    /* ---------------- Pultec EQP-1A (fitted to UAD Pultec EQP-1A Legacy) ---------------- */
    static double tab5 (double k, const double* t)          // knob 0..10 sampled at 0, 2.5, 5, 7.5, 10
    {
        k = juce::jlimit (0.0, 10.0, k) / 2.5; const int i = juce::jmin (3, (int) k); return t[i] + (t[i + 1] - t[i]) * (k - i);
    }
    static double tab5log (double k, const double* t)
    {
        k = juce::jlimit (0.0, 10.0, k) / 2.5; const int i = juce::jmin (3, (int) k);
        return std::exp (std::log (t[i]) + (std::log (t[i + 1]) - std::log (t[i])) * (k - i));
    }

    void designPultec()
    {
        int k = 0;
        auto add = [&] () -> MatchedBiquad& { active[nActive++] = k; return st[(size_t) k++]; };
        const bool eqIn = v (23) > 0.5f;
        if (! eqIn) { setHighShelf (add(), 2043.0, 0.65, 0.587); outGain = juce::Decibels::decibelsToGain (-0.52f); return; }   // EQ switched out: tube/transformer path only

        // LF section: boost and atten shelves on the same CPS switch, summed as parallel branches
        const int lf = juce::jlimit (0, 3, (int) std::lround (v (15)));
        const double lb = v (16), la = v (17);
        if (lb > 0.01)
        {
            static const double fc10[4] { 33.0, 76.4, 144.2, 237.0 };
            static const double g[5] { 0.0, 1.02, 7.82, 14.70, 16.50 }, sc[5] { 17.33, 17.33, 2.351, 1.156, 1.0 }, q[5] { 0.49, 0.49, 0.49, 0.46, 0.45 };
            setLowShelf (pl[0], fc10[lf] * tab5log (lb, sc), tab5 (lb, g), tab5 (lb, q));
            lfBoostOn = true;
        }
        if (la > 0.01)
        {
            static const double fc10[4] { 59.4, 102.1, 246.3, 435.1 };
            static const double g[5] { 0.0, -3.2, -8.63, -14.0, -20.2 }, sc[5] { 4.0, 4.0, 2.765, 1.6, 1.0 }, q[5] { 0.5, 0.5, 0.49, 0.46, 0.43 };
            setLowShelf (pl[1], fc10[lf] * tab5log (la, sc), tab5 (la, g), tab5 (la, q));
            lfAttenOn = true;
        }
        pultecLF = lfBoostOn || lfAttenOn;

        // HF boost: peaking, bandwidth sets peak height and width
        const double hb = v (19);
        if (hb > 0.01)
        {
            static const double lab[7] { 3000, 4000, 5000, 8000, 10000, 12000, 16000 };
            static const double fr[7] { 0.980, 1.020, 0.9955, 0.985, 0.9786, 0.9867, 0.9608 }, qf[7] { 1.02, 0.96, 1.18, 1.0, 0.80, 0.98, 2.2 };
            static const double gBW[5] { 19.88, 15.72, 13.6, 12.06, 10.87 }, qBW[5] { 0.79, 0.58, 0.49, 0.42, 0.37 };
            static const double r[5] { 0.0, 0.1007, 0.2787, 0.5397, 1.0 }, qk[5] { 1.45, 1.45, 1.0, 0.878, 1.0 };
            const int hf = juce::jlimit (0, 6, (int) std::lround (v (18)));
            const double bw = v (20);
            setPeak (add(), lab[hf] * fr[hf], tab5 (bw, gBW) * tab5 (hb, r), tab5 (bw, qBW) * tab5 (hb, qk) * qf[hf]);
        }
        // HF atten: shelf at 5 / 10 / 20 kHz
        const double ha = v (22);
        if (ha > 0.01)
        {
            static const double fc10[3] { 1982.7, 4000.1, 7948.9 }, g10[3] { -20.55, -20.63, -20.95 };
            static const double g[5] { 0.0, -1.42, -4.27, -8.13, -20.63 }, sc[5] { 0.611, 0.611, 0.464, 0.5105, 1.0 }, q[5] { 0.5, 0.5, 0.5, 0.49, 0.42 };
            const int as = juce::jlimit (0, 2, (int) std::lround (v (21)));
            setHighShelf (add(), fc10[as] * tab5log (ha, sc), tab5 (ha, g) * (-g10[as] / 20.63), tab5 (ha, q));
        }
        // insertion: +1.15 dB make-up of the tube stage, slight top-end droop of the output transformer
        setHighShelf (add(), 20000.0, -0.35, 0.5);
        outGain = juce::Decibels::decibelsToGain (1.15f);
    }
};
} // namespace sm
