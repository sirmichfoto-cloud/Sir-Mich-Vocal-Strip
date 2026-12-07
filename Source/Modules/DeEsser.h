#pragma once
#include "ModuleBase.h"
#include "DeEsserData.h"
#include <cmath>
#include <complex>
#include <vector>

namespace sm
{
/** De-esser fitted to Waves DeEsser (static curves, bursts, sidechain monitor, split-band probes).

    Sidechain: the measured Waves sidechain response (High-Pass or Band-Pass, scaled with Freq) realised as a
    minimum-phase FIR. Detector: peak with 0.6 ms decay. Static curve: 0.855 dB of reduction per dB over
    threshold (about 7:1), soft ceiling near 26 dB. Gain smoothing in dB: attack 0.9 ms, two-stage release
    (73 % 11 ms + 27 % 36 ms). Split: dynamic 1st-order high shelf, corner 0.32 x Freq, whose top gain is
    the reduction; Wideband: the whole signal. Listen = sidechain signal. */
class DeEsser : public Module
{
public:
    explicit DeEsser (juce::AudioProcessorValueTreeState& s) : Module (s, "deesser")
    {
        thr = p ("thr"); freq = p ("freq"); scMode = p ("sc"); audio = p ("audio"); listen = p ("listen");
    }

    void prepare (double sr, int maxBlock, int numCh) override
    {
        Module::prepare (sr, maxBlock, numCh);
        firLen = sr > 60000.0 ? 1024 : 512;
        for (auto& h : hist) h.assign ((size_t) (2 * firLen), 0.0f);
        fir.assign ((size_t) firLen, 0.0f);
        aD = (float) std::exp (-1.0 / (0.0006 * sr));
        aA = (float) std::exp (-1.0 / (0.0009 * sr));
        aR1 = (float) std::exp (-1.0 / (0.01112 * sr));
        aR2 = (float) std::exp (-1.0 / (0.03553 * sr));
        keyF = -1.0f; keyM = -1;
        reset();
    }

    void reset() override
    {
        for (auto& h : hist) std::fill (h.begin(), h.end(), 0.0f);
        hp = 0; env = 0.0f; G1 = G2 = 0.0f;
        for (int c = 0; c < 2; ++c) { lp[c] = 0.0f; xp[c] = 0.0f; }
    }

    void process (juce::AudioBuffer<float>& buffer) override
    {
        const int n = buffer.getNumSamples(), nch = juce::jmin (2, buffer.getNumChannels());
        const float fk = juce::jlimit (2000.0f, 16000.0f, freq->load());
        const int mode = scMode->load() > 0.5f ? 0 : 1;          // 0 = high-pass, 1 = band-pass (GUI: BAND PASS | HIGH PASS)
        if (mode != keyM || std::abs (fk - keyF) > 0.002f * keyF) { keyM = mode; keyF = fk; designFir (fk, mode); }

        const float th = juce::jlimit (-80.0f, 0.0f, thr->load()) - 2.35f;
        const bool split = audio->load() < 0.5f, mon = listen->load() > 0.5f;
        const double wc = juce::jmin (0.32 * fk, 0.45 * sampleRate);
        const float K = (float) std::tan (juce::MathConstants<double>::pi * wc / sampleRate);
        const float b0 = K / (1.0f + K), a1 = (K - 1.0f) / (1.0f + K);
        float grMax = 0.0f;

        float* ch[2] { buffer.getWritePointer (0), buffer.getWritePointer (nch > 1 ? 1 : 0) };
        for (int i = 0; i < n; ++i)
        {
            float sc[2] {}, x[2];
            for (int c = 0; c < 2; ++c)
            {
                x[c] = ch[c][i];
                auto& h = hist[c];
                h[(size_t) hp] = h[(size_t) (hp + firLen)] = x[c];
                const float* hs = h.data() + hp + 1;            // hs[firLen-1] is the newest sample
                float acc = 0.0f;
                for (int k = 0; k < firLen; ++k) acc += fir[(size_t) k] * hs[firLen - 1 - k];
                sc[c] = acc;
            }
            hp = (hp + 1) % firLen;

            const float v = juce::jmax (std::abs (sc[0]), std::abs (sc[1]));
            env = juce::jmax (v, aD * env);
            float t = 0.855f * juce::jmax (0.0f, 20.0f * std::log10 (env + 1.0e-12f) - th);
            if (t > 22.0f) t = 22.0f + 4.2f * (1.0f - std::exp (-(t - 22.0f) / 4.2f));
            G1 = t > G1 ? aA * G1 + (1.0f - aA) * t : aR1 * G1 + (1.0f - aR1) * t;
            G2 = t > G2 ? aA * G2 + (1.0f - aA) * t : aR2 * G2 + (1.0f - aR2) * t;
            const float gr = 0.725f * G1 + 0.275f * G2;
            grMax = juce::jmax (grMax, gr);
            const float g = juce::Decibels::decibelsToGain (-gr);

            for (int c = 0; c < nch; ++c)
            {
                float y;
                if (mon) y = sc[c];
                else if (split)
                {
                    lp[c] = b0 * x[c] + b0 * xp[c] - a1 * lp[c]; xp[c] = x[c];
                    y = g * x[c] + (1.0f - g) * lp[c];
                }
                else y = g * x[c];
                ch[c][i] = y;
            }
        }
        meterGR.store (-grMax);
    }

private:
    /** Minimum-phase FIR from the measured sidechain magnitude at this Freq (interpolated between the
        measured Freq settings on a normalised frequency axis). */
    void designFir (float fk, int mode)
    {
        const int M = 4096;
        const float (*tab)[160] = mode == 0 ? deeMag_hp : deeMag_bp;
        int j = 0; while (j < 3 && fk > deeKnob[j + 1]) ++j;
        const float w = juce::jlimit (0.0f, 1.0f, std::log (fk / deeKnob[j]) / std::log (deeKnob[j + 1] / deeKnob[j]));
        auto magDb = [&] (double f)
        {
            const double u = juce::jlimit ((double) deeU0, (double) deeU1, f / fk);
            const double x = std::log (u / deeU0) / std::log ((double) deeU1 / deeU0) * (deeN - 1);
            const int i0 = juce::jlimit (0, deeN - 2, (int) x); const double fr = x - i0;
            auto at = [&] (int r) { return tab[r][i0] + (tab[r][i0 + 1] - tab[r][i0]) * fr; };
            // above 21.5 kHz the measurement is held (the table already holds it); keep the same for higher rates
            return (1.0 - w) * at (j) + w * at (j + 1);
        };
        std::vector<std::complex<double>> X ((size_t) M);
        for (int k = 0; k <= M / 2; ++k)
        {
            double f = (double) k * sampleRate / M;
            if (f > 21500.0) f = 21500.0;
            X[(size_t) k] = std::log (std::pow (10.0, magDb (f) / 20.0) + 1e-6);
        }
        for (int k = M / 2 + 1; k < M; ++k) X[(size_t) k] = X[(size_t) (M - k)];
        fft (X, true);                                              // real cepstrum
        for (int k = 1; k < M / 2; ++k) { X[(size_t) k] *= 2.0; X[(size_t) (M - k)] = 0.0; }
        X[(size_t) (M / 2)] *= 1.0;
        fft (X, false);
        for (auto& c : X) c = std::exp (c);
        fft (X, true);                                              // min-phase impulse response
        for (int k = 0; k < firLen; ++k)
        {
            const int t0 = firLen * 3 / 4; const double win = k < t0 ? 1.0 : 0.5 + 0.5 * std::cos (juce::MathConstants<double>::pi * (k - t0) / (firLen - t0));
            fir[(size_t) k] = (float) (X[(size_t) k].real() * win);
        }
    }

    /** In-place radix-2 FFT; inverse includes 1/N. */
    static void fft (std::vector<std::complex<double>>& a, bool inverse)
    {
        const int n = (int) a.size();
        for (int i = 1, j = 0; i < n; ++i)
        {
            int bit = n >> 1; for (; j & bit; bit >>= 1) j ^= bit; j ^= bit;
            if (i < j) std::swap (a[(size_t) i], a[(size_t) j]);
        }
        for (int len = 2; len <= n; len <<= 1)
        {
            const double ang = 2.0 * juce::MathConstants<double>::pi / len * (inverse ? 1.0 : -1.0);
            const std::complex<double> wl (std::cos (ang), std::sin (ang));
            for (int i = 0; i < n; i += len)
            {
                std::complex<double> wv (1.0);
                for (int k = 0; k < len / 2; ++k)
                {
                    const auto u = a[(size_t) (i + k)], v = a[(size_t) (i + k + len / 2)] * wv;
                    a[(size_t) (i + k)] = u + v; a[(size_t) (i + k + len / 2)] = u - v; wv *= wl;
                }
            }
        }
        if (inverse) for (auto& x : a) x /= (double) n;
    }

    std::atomic<float> *thr, *freq, *scMode, *audio, *listen;
    std::vector<float> hist[2], fir;
    int firLen = 256, hp = 0, keyM = -1;
    float keyF = -1.0f, env = 0.0f, G1 = 0.0f, G2 = 0.0f, aD = 0.9f, aA = 0.9f, aR1 = 0.99f, aR2 = 0.999f;
    float lp[2] {}, xp[2] {};
};
} // namespace sm
