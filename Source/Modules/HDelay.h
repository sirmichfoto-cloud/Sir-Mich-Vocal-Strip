#pragma once
#include "ModuleBase.h"
#include <cmath>
#include <vector>

namespace sm
{
static const double hdLoFiRates[6] { 44100, 48000, 88200, 96000, 176400, 192000 };
static const float hdLoFi[6][7][5] {   // H-Delay LoFi low-pass (fitted: 8th-order Butterworth 6 kHz + 6th-order elliptic 7.6 kHz), b0 b1 b2 a1 a2
  { { 0.000189134729f, 0.000378269458f, 0.000189134729f, -0.754408966f, 0.149439286f }, { 1.0f, 2.0f, 1.0f, -0.806634586f, 0.229011749f }, { 1.0f, 2.0f, 1.0f, -0.924949699f, 0.409280071f }, { 1.0f, 2.0f, 1.0f, -1.14423464f, 0.743388948f }, { 0.0130336656f, 0.0213975739f, 0.0130336656f, -1.02223568f, 0.319864398f }, { 1.0f, 0.418711573f, 1.0f, -0.882490502f, 0.583842451f }, { 1.0f, -0.0893282773f, 1.0f, -0.803943309f, 0.866940035f } },
  { { 0.000107911285f, 0.000215822569f, 0.000107911285f, -0.835073472f, 0.18097223f }, { 1.0f, 2.0f, 1.0f, -0.89059758f, 0.259495176f }, { 1.0f, 2.0f, 1.0f, -1.01533986f, 0.435907398f }, { 1.0f, 2.0f, 1.0f, -1.24277336f, 0.757546944f }, { 0.0102941317f, 0.0161541326f, 0.0102941317f, -1.1012348f, 0.355775354f }, { 1.0f, 0.219819538f, 1.0f, -0.999879428f, 0.60338853f }, { 1.0f, -0.291579054f, 1.0f, -0.955222f, 0.872792017f } },
  { { 1.62783737e-06f, 3.25567474e-06f, 1.62783737e-06f, -1.29398132f, 0.421902628f }, { 1.0f, 2.0f, 1.0f, -1.35354408f, 0.48735369f }, { 1.0f, 2.0f, 1.0f, -1.47936964f, 0.625618205f }, { 1.0f, 2.0f, 1.0f, -1.68389215f, 0.850359536f }, { 0.00281435408f, 0.00207157913f, 0.00281435408f, -1.5024929f, 0.58608336f }, { 1.0f, -1.01713013f, 1.0f, -1.54473915f, 0.743912467f }, { 1.0f, -1.34794189f, 1.0f, -1.61882155f, 0.918669703f } },
  { { 8.88199322e-07f, 1.77639864e-06f, 8.88199322e-07f, -1.34350206f, 0.454196154f }, { 1.0f, 2.0f, 1.0f, -1.40173993f, 0.51723237f }, { 1.0f, 2.0f, 1.0f, -1.52378987f, 0.649338274f }, { 1.0f, 2.0f, 1.0f, -1.71939291f, 0.86105748f }, { 0.00247284925f, 0.0014293259f, 0.00247284925f, -1.54159306f, 0.613097806f }, { 1.0f, -1.14261976f, 1.0f, -1.59108532f, 0.761114242f }, { 1.0f, -1.43904736f, 1.0f, -1.66928112f, 0.924388994f } },
  { { 1.01207767e-08f, 2.02415533e-08f, 1.01207767e-08f, -1.61794296f, 0.655608048f }, { 1.0f, 2.0f, 1.0f, -1.66149963f, 0.700178702f }, { 1.0f, 2.0f, 1.0f, -1.74847499f, 0.789178819f }, { 1.0f, 2.0f, 1.0f, -1.87684221f, 0.920534369f }, { 0.00132634319f, -0.000834709874f, 0.00132634319f, -1.74594241f, 0.768849915f }, { 1.0f, -1.70903387f, 1.0f, -1.80642721f, 0.859898917f }, { 1.0f, -1.82079829f, 1.0f, -1.87844681f, 0.956730462f } },
  { { 5.34787079e-09f, 1.06957416e-08f, 5.34787079e-09f, -1.64652218f, 0.678779458f }, { 1.0f, 2.0f, 1.0f, -1.68779113f, 0.720856918f }, { 1.0f, 2.0f, 1.0f, -1.7697534f, 0.804424922f }, { 1.0f, 2.0f, 1.0f, -1.88965004f, 0.926670472f }, { 0.00126054331f, -0.000982403763f, 0.00126054331f, -1.76610416f, 0.785606053f }, { 1.0f, -1.75202463f, 1.0f, -1.8249811f, 0.870386957f }, { 1.0f, -1.84795261f, 1.0f, -1.89381556f, 0.960090295f } }
};

/** Hybrid digital/analog-style delay, fitted to measurements of Waves H-Delay Stereo (second tab of Tape Delay).

    Measured and reproduced:
      - Delay 1..3500 ms (or tempo-synced note values 1/64T..2 bars); Feedback 0..200 % (loop gain 0..2).
      - A peak-driven level control sits at the delay-line input (input + feedback): gain reduction
        GR = 6.0 dB x peak^0.8 (peak in full scale, instant attack, ~3 ms release - which also gives its 3rd harmonic). It makes the first echo
        of a loud input a little quieter and keeps 100..200 % feedback from running away (it settles at ~-6 dBFS).
      - HiPass / LoPass in the loop (2nd order, Q 0.8), Off at the ends; log scale 19 Hz * 2^(10 v).
      - LoFi: steep 6-7.6 kHz low-pass (fitted) + 12-bit quantising in the loop.
      - Analog 1..4: the measured colour of each mode (low cut / tilt / low bump), its noise floor
        (-101 / -84 / -104 / -107 dBFS) and, for mode 2, the 2nd-harmonic saturation (-35 dB at 0 dBFS) and -0.7 dB level.
      - Modulation: delay-time LFO 0.1 Hz..6 kHz, depth up to 35 ms, rectified-sine sweep (limited at high rates as measured).
      - Ping-pong (starts left), Phase L/R invert, Mix, Output +-18 dB. */
class HDelay : public Module
{
public:
    explicit HDelay (juce::AudioProcessorValueTreeState& s) : Module (s, "tapedelay")
    {
        dly = p ("hdly"); sync = p ("hsync"); note = p ("hnote"); fb = p ("hfb"); pp = p ("hpp"); mix = p ("hmix");
        out = p ("hout"); ana = p ("hana"); lofi = p ("hlofi"); rate = p ("hrate"); dep = p ("hdep");
        hp = p ("hhp"); lp = p ("hlp"); phl = p ("hphl"); phr = p ("hphr");
    }

    void prepare (double sr, int maxBlock, int numCh) override
    {
        Module::prepare (sr, maxBlock, numCh);
        len = 1; while (len < (int) (3.6 * sr) + 4096) len <<= 1;
        for (auto& b : buf) b.assign ((size_t) len, 0.0f);
        int bi = 0; double best = 1e9;
        for (int k = 0; k < 6; ++k) if (std::abs (hdLoFiRates[k] - sr) < best) { best = std::abs (hdLoFiRates[k] - sr); bi = k; }
        lfIdx = bi;
        relC = (float) std::exp (-1.0 / (relMs * 1.0e-3 * sr));
        reset();
    }

    void reset() override
    {
        for (auto& b : buf) std::fill (b.begin(), b.end(), 0.0f);
        wp = 0; for (int c = 0; c < 2; ++c) { env[c] = 0; fbs[c] = 0; for (auto& f : hpf[c]) f.z1 = f.z2 = 0; for (auto& f : lpf[c]) f.z1 = f.z2 = 0;
            for (auto& f : lfs[c]) f.z1 = f.z2 = 0; for (auto& f : col[c]) f.z1 = f.z2 = 0; }
        dCur = -1.0; lph = 0.0; hpK = lpK = -1.0f; anaK = -1;
    }

    void process (juce::AudioBuffer<float>& b) override
    {
        const int n = b.getNumSamples(), nch = juce::jmin (2, b.getNumChannels());
        float* L = b.getWritePointer (0); float* R = nch > 1 ? b.getWritePointer (1) : nullptr;
        const double fs = sampleRate;

        static const double beats[20] { 1.0/24, 1.0/16, 3.0/32, 1.0/12, 1.0/8, 3.0/16, 1.0/6, 1.0/4, 3.0/8, 1.0/3, 1.0/2, 3.0/4,
                                        2.0/3, 1.0, 1.5, 4.0/3, 2.0, 3.0, 4.0, 8.0 };   // 1/64T 1/64 1/64D 1/32T .. 1/2D 1 bar 2 bars (beats)
        double dms = juce::jlimit (1.0f, 3500.0f, dly->load());
        if (sync->load() > 0.5f) dms = 60000.0 / juce::jmax (20.0, hostBpm) * beats[juce::jlimit (0, 19, (int) std::lround (note->load()))];
        const double dTarget = juce::jlimit (1.0, 3500.0, dms) * 1e-3 * fs;
        if (dCur < 0.0) dCur = dTarget;
        const double dA = 1.0 - std::exp (-1.0 / (0.08 * fs));          // tape-like glide on time changes

        const float g = juce::jlimit (0.0f, 200.0f, fb->load()) * 0.01f;
        const bool ping = pp->load() > 0.5f;
        const float wet = juce::jlimit (0.0f, 1.0f, mix->load() * 0.01f);
        const float og = juce::Decibels::decibelsToGain (juce::jlimit (-18.0f, 18.0f, out->load()));
        const float sL = phl->load() > 0.5f ? -1.0f : 1.0f, sR = phr->load() > 0.5f ? -1.0f : 1.0f;
        const int am = juce::jlimit (0, 4, (int) std::lround (ana->load()));
        const bool lo = lofi->load() > 0.5f;
        const double rt = juce::jlimit (0.1f, 6000.0f, rate->load());
        const double dd = juce::jlimit (0.0f, 100.0f, dep->load()) * 0.01;
        const double modAmp = dd * std::min (0.035, 0.0907 / rt) * fs;   // samples (max slope 0.57 at 100 %, as measured)
        const float hpF = juce::jlimit (19.0f, 20100.0f, hp->load()), lpF = juce::jlimit (19.0f, 20100.0f, lp->load());
        const bool hpOn = hpF > 19.5f, lpOn = lpF < 20000.0f;
        if (hpF != hpK) { for (auto& f : hpf) f[0].hp (hpF, 0.8, fs); hpK = hpF; }
        if (lpF != lpK) { for (auto& f : lpf) f[0].lp (lpF, 0.8, fs); lpK = lpF; }
        if (am != anaK) { setColour (am); anaK = am; }
        static const float nLev[5] { 0.0f, 8.9e-6f, 6.6e-5f, 6.3e-6f, 4.5e-6f };   // -101 / -84 / -104 / -107 dBFS rms
        const int m = len - 1;

        for (int i = 0; i < n; ++i)
        {
            const float xl = L[i], xr = R ? R[i] : xl;
            dCur += dA * (dTarget - dCur);
            lph += rt / fs; if (lph >= 1.0) lph -= 1.0;
            const double d = dCur + modAmp * std::abs (std::sin (juce::MathConstants<double>::pi * lph * 2.0));
            float rd[2];
            for (int c = 0; c < 2; ++c) rd[c] = read (buf[c], (double) wp - d - 1.0);
            float v[2];
            if (ping) { v[0] = 0.70710678f * (xl + xr) + g * rd[1]; v[1] = g * rd[0]; }   // mono sum / sqrt2 into the left line (measured)
            else      { v[0] = xl + g * rd[0];      v[1] = xr + g * rd[1]; }
            for (int c = 0; c < 2; ++c)
            {
                float s = v[c];
                // level control at the line input (measured law)
                const float a = std::abs (s); env[c] = a > env[c] ? a : relC * env[c] + (1.0f - relC) * a;
                s *= std::pow (10.0f, -0.3f * std::pow (env[c], 0.8f));
                if (hpOn) s = hpf[c][0].tick (s);
                if (lpOn) s = lpf[c][0].tick (s);
                if (am > 0)
                {
                    s = col[c][0].tick (s);
                    if (am == 2) s = g2 * (s + k2 * s * s - k3 * s * s * s);
                    s += nLev[am] * noise();
                }
                if (lo)
                {
                    for (int k = 0; k < 7; ++k) s = lfs[c][k].tick (s);
                    s = std::round (s * 2048.0f) / 2048.0f;
                }
                buf[c][(size_t) (wp & m)] = s;
            }
            ++wp;
            const float wl = sL * rd[0], wr = sR * rd[1];
            L[i] = og * ((1.0f - wet) * xl + wet * wl);
            if (R) R[i] = og * ((1.0f - wet) * xr + wet * wr);
        }
    }

private:
    struct BQ
    {
        double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
        float tick (float x) { const double y = b0 * x + z1; z1 = b1 * x - a1 * y + z2; z2 = b2 * x - a2 * y; return (float) y; }
        void set (double B0, double B1, double B2, double A0, double A1, double A2) { b0 = B0 / A0; b1 = B1 / A0; b2 = B2 / A0; a1 = A1 / A0; a2 = A2 / A0; }
        void lp (double f, double q, double fs) { f = std::min (f, 0.45 * fs); const double w = juce::MathConstants<double>::twoPi * f / fs, c = std::cos (w), al = std::sin (w) / (2 * q); set ((1 - c) / 2, 1 - c, (1 - c) / 2, 1 + al, -2 * c, 1 - al); }
        void hp (double f, double q, double fs) { f = std::min (f, 0.45 * fs); const double w = juce::MathConstants<double>::twoPi * f / fs, c = std::cos (w), al = std::sin (w) / (2 * q); set ((1 + c) / 2, -(1 + c), (1 + c) / 2, 1 + al, -2 * c, 1 - al); }
        void shelf (double f, double gDb, bool low, double fs)
        {
            const double A = std::pow (10.0, gDb / 40.0), w = juce::MathConstants<double>::twoPi * f / fs, c = std::cos (w), al = std::sin (w) / 2 * std::sqrt (2.0), sa = 2 * std::sqrt (A) * al;
            if (low) set (A * ((A + 1) - (A - 1) * c + sa), 2 * A * ((A - 1) - (A + 1) * c), A * ((A + 1) - (A - 1) * c - sa), (A + 1) + (A - 1) * c + sa, -2 * ((A - 1) + (A + 1) * c), (A + 1) + (A - 1) * c - sa);
            else     set (A * ((A + 1) + (A - 1) * c + sa), -2 * A * ((A - 1) + (A + 1) * c), A * ((A + 1) + (A - 1) * c - sa), (A + 1) - (A - 1) * c + sa, 2 * ((A - 1) - (A + 1) * c), (A + 1) - (A - 1) * c - sa);
        }
        void peak (double f, double gDb, double q, double fs)
        {
            const double A = std::pow (10.0, gDb / 40.0), w = juce::MathConstants<double>::twoPi * f / fs, c = std::cos (w), al = std::sin (w) / (2 * q);
            set (1 + al * A, -2 * c, 1 - al * A, 1 + al / A, -2 * c, 1 - al / A);
        }
    };
    /** Analog-mode colour (measured on the first echo): 1 low cut, 2 gentle top tilt, 3 low dip, 4 low bump. */
    void setColour (int am)
    {
        const double fs = sampleRate;
        for (int c = 0; c < 2; ++c)
        {
            auto& f = col[c][0];
            if (am == 1) { const double w = std::tan (juce::MathConstants<double>::pi * 52.0 / fs); f.set (1.0, -1.0, 0.0, 1.0 + w, w - 1.0, 0.0); }   // 1st-order low cut
            else if (am == 2) f.shelf (3000.0, -0.8, false, fs);
            else if (am == 3) f.peak (105.0, -11.0, 1.2, fs);
            else if (am == 4) f.shelf (80.0, 1.6, true, fs);
            for (int k = 0; k < 7; ++k) { const float* q = hdLoFi[lfIdx][k]; lfs[c][k].b0 = q[0]; lfs[c][k].b1 = q[1]; lfs[c][k].b2 = q[2]; lfs[c][k].a1 = q[3]; lfs[c][k].a2 = q[4]; }
        }
    }
    float read (const std::vector<float>& b, double pos) const
    {
        const int m = len - 1; const double f = std::floor (pos); const float t = (float) (pos - f); const long i = (long) f;
        const float y0 = b[(size_t) ((i - 1) & m)], y1 = b[(size_t) (i & m)], y2 = b[(size_t) ((i + 1) & m)], y3 = b[(size_t) ((i + 2) & m)];
        const float a = 0.5f * (y3 - y0) + 1.5f * (y1 - y2), bq = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3, cq = 0.5f * (y2 - y0);
        return ((a * t + bq) * t + cq) * t + y1;
    }
    float noise() { seed = seed * 1664525u + 1013904223u; return ((float) (seed >> 9) * (1.0f / 4194304.0f) - 1.0f) * 1.732f; }

    std::atomic<float> *dly {}, *sync {}, *note {}, *fb {}, *pp {}, *mix {}, *out {}, *ana {}, *lofi {}, *rate {}, *dep {}, *hp {}, *lp {}, *phl {}, *phr {};
    std::vector<float> buf[2]; int len = 1; long wp = 0;
    float env[2] {}, fbs[2] {}, relC = 0.999f, relMs = 3.0f, k2 = 0.072f, k3 = 0.0f, g2 = 0.92f, hpK = -1, lpK = -1; int anaK = -1, lfIdx = 1;
    BQ hpf[2][1], lpf[2][1], col[2][1], lfs[2][7];
    double dCur = -1.0, lph = 0.0; uint32_t seed = 0x5eedu;
};
} // namespace sm
