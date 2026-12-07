#pragma once
#include "ModuleBase.h"
#include <cmath>
#include <vector>
#include <array>

namespace sm
{
/** Eventide H910 Dual Harmonizer, built from the H910 instruction manual / plug-in manual and Eventide's notes:

    - mono H910 units, each:  input level -> analog sum with feedback -> anti-alias LP (20 Hz..12 kHz +-1 dB)
      -> dbx 2:1 RMS compressor -> 11-bit A/D (clips: the LIMIT lamp) at a free-running ~33.488 kHz clock
      -> memory -> D/A clocked at ratio x the A/D clock (zero-order hold) -> reconstruction LP -> dbx 1:2 expander.
    - pitch change: two read heads half a window (512 words) apart, window 1024 words (~30 ms),
      triangle crossfade (the H910 "glitch"); ADD'L DELAY 30 / 60 ms ahead of the window.
    - DELAY ONLY: one head, 0..112.5 ms in 7.5 ms steps (buttons 7.5 / 15 / 30 / 60).
    - FEEDBACK: main output back to the input; unity at ~90 % (oscillates above it).
    - ANTI-FEEDBACK: ratio wobbles up/down around 1.0, deeper and faster with the knob.
    - ENV: envelope follower moves the ratio from 1.0 towards the MANUAL setting.
    - clock drift: slow random drift of the ratio (the flickering readout / chorusing).
    - Dual: Stereo Feedback MONO / STEREO (cross) / BOTH; per-unit level and pan; global mix.
    The core runs 4x oversampled (192 kHz at 48 kHz host rate) so the A/D and D/A clocks are rendered with
    sub-sample timing. */
class H910 : public Module
{
public:
    explicit H910 (juce::AudioProcessorValueTreeState& s) : Module (s, "h9")
    {
        const char* pre[2] { "a", "b" };
        for (int u = 0; u < 2; ++u)
        {
            auto q = [&] (const char* n) { return p ((std::string (pre[u]) + n).c_str()); };
            U[u].inl = q ("inl"); U[u].fb = q ("fb"); U[u].man = q ("man"); U[u].af = q ("af"); U[u].pcs = q ("pcs");
            U[u].line = q ("line"); U[u].dOnly = q ("do"); U[u].d75 = q ("d1"); U[u].d15 = q ("d2"); U[u].d30 = q ("d3"); U[u].d60 = q ("d4");
            U[u].lvl = q ("lvl"); U[u].pan = q ("pan");
        }
        sfb = p ("sfb"); mix = p ("mix");
    }

    void prepare (double sr, int maxBlock, int numCh) override
    {
        Module::prepare (sr, maxBlock, numCh);
        os = juce::jmax (1, (int) std::ceil (176400.0 / sr));
        fo = sr * os;
        for (int u = 0; u < 2; ++u)
        {
            auto& x = U[u];
            x.mem.assign (memLen, 0.0f);
            designLP (x.inLP, 13500.0, fo); designLP (x.outLP, 13500.0, fo);
            x.rng = 0x1234567u + 7919u * (uint32_t) u;
        }
        for (auto& d : dec) designLP (d.f, 0.42 * sr, fo);
        reset();
    }

    void reset() override
    {
        for (auto& x : U)
        {
            std::fill (x.mem.begin(), x.mem.end(), 0.0f);
            for (auto& b : x.inLP) b.reset();
            for (auto& b : x.outLP) b.reset();
            x.w = 4096; x.r = 0.0; x.adcPh = x.dacPh = 0.0; x.prevIn = 0.0f; x.held = 0.0f; x.y = 0.0f;
            x.cEnv = x.eEnv = 1.0e-4f; x.env = 0.0f; x.afPh = 0.0; x.drift = x.driftT = 0.0; x.driftCnt = 0;
            x.ratioSm = -1.0; x.hp = x.hpX = 0.0f; x.started = false;
        }
        for (auto& d : dec) d.reset();
    }

    void process (juce::AudioBuffer<float>& buffer) override
    {
        const int n = buffer.getNumSamples(), nch = juce::jmin (2, buffer.getNumChannels());
        float* L = buffer.getWritePointer (0);
        float* R = nch > 1 ? buffer.getWritePointer (1) : nullptr;
        const float m = juce::jlimit (0.0f, 1.0f, mix->load() * 0.01f);
        const int fbMode = (int) std::lround (sfb->load());

        float gIn[2], gFb[2], gL[2], gR[2]; double man[2]; int mode[2]; bool dOnly[2], on[2]; double extra[2]; float afAmt[2];
        for (int u = 0; u < 2; ++u)
        {
            auto& x = U[u];
            on[u] = x.line->load() > 0.5f;
            gIn[u] = juce::Decibels::decibelsToGain (x.inl->load());
            gFb[u] = 1.1f * std::pow (juce::jlimit (0.0f, 1.0f, x.fb->load() * 0.01f), 0.8f);   // ~unity at 90 %
            const float lv = juce::jlimit (0.0f, 1.0f, x.lvl->load() * 0.01f);
            const double th = (juce::jlimit (-100.0f, 100.0f, x.pan->load()) + 100.0f) / 200.0 * (0.5 * juce::MathConstants<double>::pi);
            gL[u] = on[u] ? lv * (float) std::cos (th) * 1.41421356f : 0.0f;
            gR[u] = on[u] ? lv * (float) std::sin (th) * 1.41421356f : 0.0f;
            man[u] = juce::jlimit (0.5, 2.0, (double) x.man->load());
            mode[u] = (int) std::lround (x.pcs->load());
            dOnly[u] = x.dOnly->load() > 0.5f;
            const int b75 = x.d75->load() > 0.5f, b15 = x.d15->load() > 0.5f, b30 = x.d30->load() > 0.5f, b60 = x.d60->load() > 0.5f;
            extra[u] = dOnly[u] ? 7.5 * (b75 + 2 * b15 + 4 * b30 + 8 * b60) : 30.0 * (b30 + b60);   // ms
            afAmt[u] = juce::jlimit (0.0f, 10.0f, x.af->load()) * 0.1f;
        }

        const double fsV = 33488.0;
        const double envA = 1.0 - std::exp (-1.0 / (0.010 * fo)), envR = 1.0 - std::exp (-1.0 / (0.200 * fo));
        const float rmsA = (float) (1.0 - std::exp (-1.0 / (0.008 * fo)));
        const double ratioG = 1.0 - std::exp (-1.0 / (0.015 * fo));
        const float hpA = (float) std::exp (-2.0 * juce::MathConstants<double>::pi * 15.0 / fo);

        for (int i = 0; i < n; ++i)
        {
            const float dryL = L[i], dryR = R ? R[i] : dryL;
            const float inMono = 0.5f * (dryL + dryR);
            float accL = 0.0f, accR = 0.0f;
            for (int k = 0; k < os; ++k)
            {
                const float xin = k == 0 ? inMono * (float) os : 0.0f;    // zero-stuffed: the input LP interpolates
                const float y0 = U[0].y, y1 = U[1].y;
                float fbIn[2];
                fbIn[0] = fbMode == 0 ? gFb[0] * y0 : fbMode == 1 ? gFb[1] * y1 : 0.7f * (gFb[0] * y0 + gFb[1] * y1);
                fbIn[1] = fbMode == 0 ? gFb[1] * y1 : fbMode == 1 ? gFb[0] * y0 : 0.7f * (gFb[0] * y0 + gFb[1] * y1);
                for (int u = 0; u < 2; ++u)
                {
                    auto& x = U[u];
                    // ---- analog input: level, feedback sum, soft input stage, anti-alias LP ----
                    float a = gIn[u] * xin;
                    float s = x.inLP[0].tick (a); s = x.inLP[1].tick (s); s = x.inLP[2].tick (s);
                    s += fbIn[u];
                    s = s / std::sqrt (1.0f + 0.04f * s * s);                 // analog stage, soft above ~+10 dBFS
                    // ---- dbx 2:1 compressor: RMS detector on its own output (feedback type), so the
                    //      feed-forward 1:2 expander after the D/A is its exact mirror when nothing is in between ----
                    const float cG = juce::jmin (refL / std::sqrt (juce::jmax (x.cEnv, 1.0e-12f)), 60.0f);
#ifdef H9_NOCOMP
                    const float c = s; juce::ignoreUnused (cG);
#else
                    const float c = s * cG;
#endif
                    x.cEnv += rmsA * (c * c - x.cEnv);
                    // ---- pitch ratio ----
                    double ratio = 1.0;
                    if (! dOnly[u])
                    {
                        if (mode[u] == 0) ratio = man[u];
                        else if (mode[u] == 1)
                        {
                            const double rate = 2.0 + 10.0 * afAmt[u];
                            x.afPh += rate / fo; if (x.afPh >= 1.0) x.afPh -= 1.0;
                            ratio = std::pow (2.0, (0.02 + 0.6 * afAmt[u] * afAmt[u]) / 12.0 * std::sin (juce::MathConstants<double>::twoPi * x.afPh));
                        }
                        else
                        {
                            const double e = std::abs (s);
                            x.env += (e > x.env ? envA : envR) * (e - x.env);
                            ratio = std::pow (man[u], juce::jmin (1.0, x.env / 0.35));
                        }
                        if (x.ratioSm < 0.0) x.ratioSm = ratio;
                        x.ratioSm += ratioG * (ratio - x.ratioSm);
                        ratio = x.ratioSm;
                    }
                    // free-running clock: slow random drift (~+-0.15 %)
                    if (--x.driftCnt <= 0) { x.driftCnt = (int) (fo * 0.25); x.driftT = 0.0015 * (rnd (x) * 2.0 - 1.0); }
                    x.drift += (x.driftT - x.drift) * (1.0 / (fo * 0.4));
                    const double rEff = dOnly[u] ? 1.0 : ratio * (1.0 + x.drift);
                    // ---- A/D: sample at the free-running clock, 11 bits, clip ----
                    x.adcPh += fsV / fo;
                    if (x.adcPh >= 1.0)
                    {
                        x.adcPh -= 1.0;
                        // tick fell between the previous and this oversampled step: interpolate
                        const float fr = (float) (x.adcPh * fo / fsV);
                        float v = c + fr * (x.prevIn - c);
                        v = juce::jlimit (-1.0f, 1.0f, v);
                        v = std::round (v * 1024.0f) / 1024.0f;
                        x.mem[(size_t) (x.w & (memLen - 1))] = v;
                        ++x.w;
                        if (! x.started) { x.r = (double) x.w - 2.0; x.started = true; }
                    }
                    // ---- D/A: read clock = ratio x A/D clock; two heads, triangle crossfade ----
                    const double dInc = rEff * fsV / fo;
                    x.dacPh += dInc;
                    float dacOut = x.held;
                    if (x.dacPh >= 1.0)
                    {
                        x.dacPh -= 1.0;
                        const float old = x.held;
                        const double extraW = (double) std::lround (extra[u] * 1.0e-3 * fsV);
                        if (dOnly[u])
                        {
                            const long idx = x.w - 1 - (long) std::lround (extraW);
                            x.held = x.mem[(size_t) (idx & (memLen - 1))];
                            x.r = (double) x.w - 2.0;
                        }
                        else
                        {
                            x.r += 1.0;
                            double d = (double) x.w - x.r - extraW;              // head-1 distance behind the write head
                            while (d < 1.0) { x.r -= win; d += win; }
                            while (d >= win + 1.0) { x.r += win; d -= win; }
                            double d2 = d + win / 2; if (d2 >= win + 1.0) d2 -= win;   // second head, half a window away
                            const long r1 = (long) x.r, r2 = (long) x.r + (long) (d - d2);
                            const double ph = (d - 1.0) / win;                     // 0..1 across the window
                            const float g1 = (float) (1.0 - std::abs (2.0 * ph - 1.0));
                            x.held = g1 * x.mem[(size_t) (r1 & (memLen - 1))] + (1.0f - g1) * x.mem[(size_t) (r2 & (memLen - 1))];
                        }
                        const float fr = (float) (x.dacPh / dInc);               // part of this step after the D/A edge
                        dacOut = old + fr * (x.held - old);
                    }
                    // ---- reconstruction LP, dbx 1:2 expander, DC block ----
                    float o = x.outLP[0].tick (dacOut); o = x.outLP[1].tick (o); o = x.outLP[2].tick (o);
                    x.eEnv += rmsA * (o * o - x.eEnv);
                    const float eG = std::sqrt (juce::jmax (x.eEnv, 1.0e-12f)) / refL;
                    #ifndef H9_NOCOMP
                    o *= juce::jmin (eG, 8.0f);
#endif
                    const float hpo = o - x.hpX + hpA * x.hp; x.hpX = o; x.hp = hpo;
                    x.y = hpo;
                    x.prevIn = c;
                }
                // decimation filter (the units' outputs are already band-limited at 13.5 kHz; extra LP for images)
                const float oL = gL[0] * U[0].y + gL[1] * U[1].y, oR = gR[0] * U[0].y + gR[1] * U[1].y;
                const float fL = dec[0].tick (oL), fR = dec[1].tick (oR);
                if (k == os - 1) { accL = fL; accR = fR; }
            }
            const bool anyOn = on[0] || on[1];
            const float wL = anyOn ? accL : dryL, wR = anyOn ? accR : dryR;
            L[i] = (1.0f - m) * dryL + m * wL;
            if (R) R[i] = (1.0f - m) * dryR + m * wR;
        }
    }

private:
    struct BQ
    {
        double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
        void reset() { z1 = z2 = 0; }
        float tick (float x) { const double y = b0 * x + z1; z1 = b1 * x - a1 * y + z2; z2 = b2 * x - a2 * y; return (float) y; }
        void lp (double f, double q, double fs)
        {
            const double w = juce::MathConstants<double>::twoPi * f / fs, c = std::cos (w), al = std::sin (w) / (2.0 * q), a0 = 1.0 + al;
            b0 = (1.0 - c) * 0.5 / a0; b1 = (1.0 - c) / a0; b2 = b0; a1 = -2.0 * c / a0; a2 = (1.0 - al) / a0;
        }
    };
    static void designLP (std::array<BQ, 3>& f, double fc, double fs)
    {   // 6th-order Butterworth
        const double q[3] { 0.5176381, 0.7071068, 1.9318517 };
        for (int k = 0; k < 3; ++k) f[k].lp (fc, q[k], fs);
    }
    struct Unit
    {
        std::atomic<float> *inl {}, *fb {}, *man {}, *af {}, *pcs {}, *line {}, *dOnly {}, *d75 {}, *d15 {}, *d30 {}, *d60 {}, *lvl {}, *pan {};
        std::vector<float> mem;
        std::array<BQ, 3> inLP, outLP;
        long w = 0; double r = 0.0, adcPh = 0.0, dacPh = 0.0;
        float prevIn = 0.0f, held = 0.0f, y = 0.0f, cEnv = 0.0f, eEnv = 0.0f, hp = 0.0f, hpX = 0.0f;
        double env = 0.0, afPh = 0.0, drift = 0.0, driftT = 0.0, ratioSm = -1.0; int driftCnt = 0;
        uint32_t rng = 1; bool started = false;
    };
    static double rnd (Unit& x) { x.rng = x.rng * 1664525u + 1013904223u; return (x.rng >> 8) * (1.0 / 16777216.0); }

    struct Dec
    {
        std::array<BQ, 3> f;
        void reset() { for (auto& b : f) b.reset(); }
        float tick (float x) { float y = f[0].tick (x); y = f[1].tick (y); return f[2].tick (y); }
    };

    static constexpr int memLen = 8192;          // 112.5 ms + window at 33.5 kHz fits in 8k words
    static constexpr double win = 1024.0;         // pitch window, words (~30.6 ms)
    static constexpr float refL = 0.2546f;        // dbx reference: 0 dBFS sine -> ~-4.4 dB below A/D full scale
    Unit U[2];
    std::array<Dec, 2> dec;
    int os = 4; double fo = 192000.0;
    std::atomic<float> *sfb {}, *mix {};
};
} // namespace sm
