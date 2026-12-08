#pragma once
#include "ModuleBase.h"
#include "AlterBoyData.h"
#include <cmath>
#include <vector>
#include <complex>

namespace sm
{
/** Monophonic pitch + formant shifter, fitted to Soundtoys Little AlterBoy.

    Engine (v2): phase vocoder with identity phase locking (Laroche-Dolson peak regions) for the pitch shift,
    and a cepstral spectral envelope for the formants: after the shift, every bin is re-weighted by
    E(k / beta) / E(k / alpha)  (alpha = pitch ratio, beta = formant ratio), so the formants stay put or move
    independently. No pitch marks or grains -> no tearing on breaths, consonants or unstable pitch.

    Little AlterBoy behaviour reproduced (measured):
      - Transpose: exact semitone pitch shift with formants kept.
      - Formant: spectral envelope scaled by 2^(F/12); Link adds the pitch shift to the formant shift.
      - Quantize: nearest semitone of (input + Pitch), ~15 ms transitions.  Robot: monotone C4 + Pitch.
      - Output level law of AlterBoy (pitch down / formant up quieter, measured at +-12 st).
      - Drive: measured static curves.
    Latency: 2048 samples at 48 kHz (frame length), reported to the host. */
class AlterBoy : public Module
{
public:
    explicit AlterBoy (juce::AudioProcessorValueTreeState& s) : Module (s, "formant")
    {
        pitch = p ("pitch"); link = p ("link"); formant = p ("formant"); mode = p ("mode");
        drive = p ("drive"); mix = p ("mix"); out = p ("out");
    }

    int getLatencySamples() const override { return Nf; }

    void prepare (double sr, int maxBlock, int numCh) override
    {
        Module::prepare (sr, maxBlock, numCh);
        Nf = 1; while (Nf < (int) std::lround (2048.0 * sr / 48000.0)) Nf <<= 1;
        Ha = Nf / 4; K = Nf / 2 + 1;
        win.resize ((size_t) Nf);
        for (int i = 0; i < Nf; ++i) win[(size_t) i] = 0.5 - 0.5 * std::cos (juce::MathConstants<double>::twoPi * i / Nf);
        inF.assign ((size_t) Nf, 0.0f); outAcc.assign ((size_t) (2 * Nf), 0.0f);
        for (auto& d : dry) d.assign ((size_t) (2 * Nf), 0.0f);
        X.assign ((size_t) Nf, {}); Y.assign ((size_t) Nf, {}); C.assign ((size_t) Nf, {});
        mag.assign ((size_t) K, 0.0); ph.assign ((size_t) K, 0.0); phPrev.assign ((size_t) K, 0.0);
        env.assign ((size_t) K, 1.0); omega.assign ((size_t) K, 0.0);
        isPeak.assign ((size_t) K, 0); outPhPrev.assign ((size_t) K, 0.0); outPh.assign ((size_t) K, 0.0);
        prepTwiddles();
        dec = juce::jmax (1, (int) std::lround (sr / 12000.0));
        decBuf.assign (4096, 0.0f);
        liftN = juce::jlimit (12, 120, (int) std::lround (0.0008 * sr * Nf / (2048.0 * sr / 48000.0)));
        reset();
    }

    void reset() override
    {
        std::fill (inF.begin(), inF.end(), 0.0f); std::fill (outAcc.begin(), outAcc.end(), 0.0f);
        for (auto& d : dry) std::fill (d.begin(), d.end(), 0.0f);
        std::fill (phPrev.begin(), phPrev.end(), 0.0); std::fill (outPhPrev.begin(), outPhPrev.end(), 0.0);
        std::fill (decBuf.begin(), decBuf.end(), 0.0f);
        prevPeaks.clear(); prevPeakPh.clear();
        inPos = 0; hopCnt = 0; outRd = 0; dpos = 0; dwr = 0;
        decPos = 0; decAcc = 0.0f; decCnt = 0; detCnt = 0; period = 0.01 * sampleRate; voiced = false;
        std::fill (std::begin (mh), std::end (mh), -1.0); mhPos = 0;
        curMidi = -1.0; alphaPrev = 1.0; dcX = dcY = 0.0f; firstFrame = true;
    }

    void process (juce::AudioBuffer<float>& buffer) override
    {
        const int n = buffer.getNumSamples(), nch = juce::jmin (2, buffer.getNumChannels());
        pSt = juce::jlimit (-12.0f, 12.0f, pitch->load());
        fSt = juce::jlimit (-12.0f, 12.0f, formant->load());
        md = juce::jlimit (0, 2, (int) std::lround (mode->load()));
        lk = link->load() > 0.5f;
        const float wet = juce::jlimit (0.0f, 1.0f, mix->load() * 0.01f);
        const float dr = juce::jlimit (0.0f, 10.0f, drive->load());
        // AlterBoy output level law (measured: pitch -12 -> -4.2 dB, +12 -> +2.7 dB; formant -12 -> +2.7 dB, +12 -> -3.8 dB)
        const float lawDb = (pSt >= 0 ? 0.225f : 0.35f) * pSt + (fSt >= 0 ? -0.317f : -0.225f) * fSt;
        const float og = juce::Decibels::decibelsToGain (out->load() + lawDb);

        float* L = buffer.getWritePointer (0);
        float* R = nch > 1 ? buffer.getWritePointer (1) : L;
        const int dm = 2 * Nf - 1;
        for (int i = 0; i < n; ++i)
        {
            const float xl = L[i], xr = R[i], x = 0.5f * (xl + xr);
            dry[0][(size_t) (dwr & dm)] = xl; dry[1][(size_t) (dwr & dm)] = xr;
            inF[(size_t) (inPos & (Nf - 1))] = x; ++inPos;

            decAcc += x; if (++decCnt == dec) { decBuf[(size_t) (decPos & 4095)] = decAcc / dec; ++decPos; decAcc = 0.0f; decCnt = 0; }
            if (++detCnt >= 256) { detCnt = 0; detect(); mh[mhPos & 15] = voiced ? 69.0 + 12.0 * std::log2 (sampleRate / period / 440.0) : -1.0; ++mhPos; }

            if (++hopCnt >= Ha) { hopCnt = 0; frame(); }

            float y = outAcc[(size_t) outRd]; outAcc[(size_t) outRd] = 0.0f; outRd = (outRd + 1) % (2 * Nf);
            y = shape (y, dr);
            const float dl = dry[0][(size_t) ((dwr - Nf) & dm)], drr = dry[1][(size_t) ((dwr - Nf) & dm)];
            ++dwr;
            L[i] = (1.0f - wet) * dl + wet * og * y;
            if (nch > 1) R[i] = (1.0f - wet) * drr + wet * og * y;
        }
    }

private:
    // ------------------------------------------------------------------ frame processing
    void frame()
    {
        const double twoPi = juce::MathConstants<double>::twoPi;
        // analysis
        for (int i = 0; i < Nf; ++i) X[(size_t) i] = { win[(size_t) i] * inF[(size_t) ((inPos + i) & (Nf - 1))], 0.0 };
        fft (X, false);
        double mx = 1e-20;
        for (int k = 0; k < K; ++k) { mag[(size_t) k] = std::abs (X[(size_t) k]); ph[(size_t) k] = std::arg (X[(size_t) k]); mx = std::max (mx, mag[(size_t) k]); }

        // pitch ratio for this frame
        double alpha = std::pow (2.0, pSt / 12.0);
        const double mIn = mh[(mhPos - 1 - 2) & 15];                   // detector track, ~2 hops older = centre of this frame
        if (md > 0 && mIn > 0.0)
        {
            const double target = md == 1 ? std::round (mIn + pSt) : 60.0 + pSt;
            if (curMidi < 0.0) curMidi = target;
            curMidi += (1.0 - std::exp (-(double) Ha / (0.012 * sampleRate))) * (target - curMidi);
            alpha = std::pow (2.0, (curMidi - mIn) / 12.0);
        }
        else if (md > 0) curMidi = -1.0;
        alpha = alphaPrev + 0.6 * (alpha - alphaPrev); alphaPrev = alpha;
        const double beta = std::pow (2.0, (fSt + (lk ? 12.0 * std::log2 (alpha) : 0.0)) / 12.0);
        const bool shift = std::abs (alpha - 1.0) > 1e-5;
        const bool form = std::abs (beta - alpha) > 1e-5 || shift;

        // instantaneous frequencies (in bins)
        const double hopPh = twoPi * Ha / Nf;
        for (int k = 0; k < K; ++k)
        {
            double d = ph[(size_t) k] - phPrev[(size_t) k] - hopPh * k;
            d -= twoPi * std::round (d / twoPi);
            omega[(size_t) k] = k + d / hopPh;
            phPrev[(size_t) k] = ph[(size_t) k];
        }

        if (form) envelope (mx);

        for (int k = 0; k < Nf; ++k) Y[(size_t) k] = {};
        if (! shift)
        {
            for (int k = 0; k < K; ++k) { Y[(size_t) k] = X[(size_t) k]; outPh[(size_t) k] = ph[(size_t) k]; }
            prevPeaks.clear(); prevPeakPh.clear();
        }
        else
        {
            // peaks and their regions
            peaks.clear();
            const double floorM = mx * 1e-5;
            for (int k = 2; k < K - 2; ++k)
            {
                const double m = mag[(size_t) k];
                if (m > floorM && m > mag[(size_t) k - 1] && m >= mag[(size_t) k + 1] && m > mag[(size_t) k - 2] && m >= mag[(size_t) k + 2]) peaks.push_back (k);
            }
            newPeaks.clear(); newPeakPh.clear();
            const int np = (int) peaks.size();
            for (int j = 0; j < np; ++j)
            {
                const int pk = peaks[(size_t) j];
                int lo = j == 0 ? 0 : peaks[(size_t) j - 1], hi = j == np - 1 ? K - 1 : peaks[(size_t) j + 1];
                // region bounds at the lowest bin between neighbouring peaks
                if (j > 0) { int b = pk; for (int k = pk; k > lo; --k) if (mag[(size_t) k] < mag[(size_t) b]) b = k; lo = b + 1; }
                if (j < np - 1) { int b = pk; for (int k = pk; k < hi; ++k) if (mag[(size_t) k] < mag[(size_t) b]) b = k; hi = b; }
                const double w2 = alpha * omega[(size_t) pk];
                const int s = (int) std::lround (w2 - pk);
                const int q = pk + s;
                if (q < 1 || q >= K - 1) continue;
                // phase of the shifted peak: continue the matching peak of the previous frame
                double prevPh = 0.0; bool found = false; int bd = 3;
                for (size_t t = 0; t < prevPeaks.size(); ++t) { const int dd = std::abs (prevPeaks[t] - q); if (dd < bd) { bd = dd; prevPh = prevPeakPh[t]; found = true; } }
                const double psi = found ? prevPh + hopPh * w2 : ph[(size_t) pk] + (firstFrame ? 0.0 : hopPh * (w2 - omega[(size_t) pk]));
                newPeaks.push_back (q); newPeakPh.push_back (psi);
                const double rot = psi - ph[(size_t) pk];
                const std::complex<double> rr (std::cos (rot), std::sin (rot));
                for (int k = lo; k <= hi; ++k)
                {
                    const int kk = k + s; if (kk < 0 || kk >= K) continue;
                    Y[(size_t) kk] += X[(size_t) k] * rr;
                }
            }
            prevPeaks.swap (newPeaks); prevPeakPh.swap (newPeakPh);
        }
        firstFrame = false;

        // formants: E(k / beta) / E(k / alpha)
        if (form)
        {
            for (int k = 0; k < K; ++k)
            {
                const double g = envAt (k / beta) / envAt (k / alpha);
                Y[(size_t) k] *= juce::jlimit (0.03, 31.6, g);
            }
        }

        // synthesis
        for (int k = 1; k < K - 1; ++k) Y[(size_t) (Nf - k)] = std::conj (Y[(size_t) k]);
        Y[0] = { Y[0].real(), 0.0 }; Y[(size_t) (K - 1)] = { Y[(size_t) (K - 1)].real(), 0.0 };
        fft (Y, true);
        const double sc = 1.0 / 1.5;                                  // Hann x Hann at 75 % overlap
        for (int i = 0; i < Nf; ++i)
        {
            const int o = (outRd + i) % (2 * Nf);
            outAcc[(size_t) o] += (float) (Y[(size_t) i].real() * win[(size_t) i] * sc);
        }
    }

    /** Cepstral spectral envelope of the current frame (log magnitude, liftered). */
    void envelope (double mx)
    {
        const double fl = mx * 1e-6;
        for (int k = 0; k < K; ++k) C[(size_t) k] = { std::log (mag[(size_t) k] + fl), 0.0 };
        for (int k = 1; k < K - 1; ++k) C[(size_t) (Nf - k)] = C[(size_t) k];
        fft (C, true);
        for (int i = 0; i < Nf; ++i)
        {
            const int qd = std::min (i, Nf - i);
            const double w = qd < liftN ? 1.0 : qd < liftN + 4 ? 0.5 + 0.5 * std::cos (juce::MathConstants<double>::pi * (qd - liftN) / 4.0) : 0.0;
            C[(size_t) i] *= w;
        }
        fft (C, false);
        for (int k = 0; k < K; ++k) env[(size_t) k] = std::exp (C[(size_t) k].real());
    }
    double envAt (double kf) const
    {
        if (kf <= 0.0) return env[0];
        if (kf >= K - 1) return env[(size_t) K - 1];
        const int i = (int) kf; const double f = kf - i;
        return env[(size_t) i] + f * (env[(size_t) i + 1] - env[(size_t) i]);
    }

    // ------------------------------------------------------------------ FFT (radix-2, precomputed twiddles)
    void prepTwiddles()
    {
        tw.resize ((size_t) Nf / 2);
        for (int i = 0; i < Nf / 2; ++i) tw[(size_t) i] = std::polar (1.0, -juce::MathConstants<double>::twoPi * i / Nf);
        rev.resize ((size_t) Nf);
        int bits = 0; while ((1 << bits) < Nf) ++bits;
        for (int i = 0; i < Nf; ++i) { int r = 0; for (int b = 0; b < bits; ++b) if (i & (1 << b)) r |= 1 << (bits - 1 - b); rev[(size_t) i] = r; }
    }
    void fft (std::vector<std::complex<double>>& a, bool inverse) const
    {
        const int n = Nf;
        for (int i = 0; i < n; ++i) if (i < rev[(size_t) i]) std::swap (a[(size_t) i], a[(size_t) rev[(size_t) i]]);
        for (int len = 2; len <= n; len <<= 1)
        {
            const int step = n / len, h = len / 2;
            for (int i = 0; i < n; i += len)
                for (int k = 0; k < h; ++k)
                {
                    const auto w = inverse ? std::conj (tw[(size_t) (k * step)]) : tw[(size_t) (k * step)];
                    const auto u = a[(size_t) (i + k)], v = a[(size_t) (i + k + h)] * w;
                    a[(size_t) (i + k)] = u + v; a[(size_t) (i + k + h)] = u - v;
                }
        }
        if (inverse) { const double s = 1.0 / n; for (auto& x : a) x *= s; }
    }

    // ------------------------------------------------------------------ pitch detector (Quantize / Robot)
    void detect()
    {
        const int W = 400;
        const int maxLag = juce::jlimit (16, 300, (int) std::ceil (sampleRate / dec / 70.0)), minLag = juce::jmax (6, (int) std::floor (sampleRate / dec / 1000.0));
        if (decPos < W + maxLag + 2) return;
        const int start = decPos - W - maxLag;
        double e = 0.0;
        for (int k = 0; k < W; ++k) { const float v = decBuf[(size_t) ((start + maxLag + k) & 4095)]; e += v * v; }
        if (e / W < 1.0e-7) { voiced = false; return; }
        auto df = [&] (int tau) { double s = 0.0; for (int k = 0; k < W; ++k) { const float a = decBuf[(size_t) ((start + maxLag + k) & 4095)], b = decBuf[(size_t) ((start + maxLag + k - tau) & 4095)]; s += (a - b) * (a - b); } return s; };
        double run = 0.0; int best = -1; double prev = 1.0;
        for (int tau = 1; tau <= maxLag; ++tau)
        {
            const double s = df (tau); run += s;
            const double d = run > 0.0 ? s * tau / run : 1.0;
            if (best < 0 && tau > minLag && prev < 0.15 && d >= prev) { best = tau - 1; break; }
            prev = d;
        }
        if (best < 0) { voiced = false; return; }
        double t = best;
        const double a = df (best - 1), b = df (best), c = df (best + 1), den = a - 2 * b + c;
        if (den > 0) t += juce::jlimit (-0.5, 0.5, 0.5 * (a - c) / den);
        const double P = t * dec;
        period = voiced ? 0.5 * period + 0.5 * P : P;
        voiced = true;
    }

    // ------------------------------------------------------------------ drive (measured)
    static float curve (const float* t, float x)
    {
        const float m = std::abs (x);
        if (m <= 1.0e-4f) return t[0] * (m * 1.0e4f);
        if (m >= 1.0f) return t[abNP - 1] + (t[abNP - 1] - t[abNP - 2]) / (1.0f - std::pow (1.0e-4f, 1.0f / (abNP - 1))) * (m - 1.0f);
        const float xi = std::log (m * 1.0e4f) / std::log (1.0e4f) * (abNP - 1);
        const int i0 = juce::jlimit (0, abNP - 2, (int) xi); const float f = xi - i0;
        return t[i0] + (t[i0 + 1] - t[i0]) * f;
    }
    float shape (float x, float d)
    {
        const int k = d < 2.5f ? 0 : d < 5.0f ? 1 : 2;
        const float w = (d - abDrvD[k]) / (abDrvD[k + 1] - abDrvD[k]);
        const int sg = x >= 0.0f ? 0 : 1;
        const float v = (1.0f - w) * curve (abTab[k][sg], x) + w * curve (abTab[k + 1][sg], x);
        const float y = v - dcX + 0.9995f * dcY; dcX = v; dcY = y;
        return y;
    }

    std::atomic<float> *pitch {}, *link {}, *formant {}, *mode {}, *drive {}, *mix {}, *out {};
    int Nf = 2048, Ha = 512, K = 1025, liftN = 38;
    std::vector<double> win, mag, ph, phPrev, env, omega, outPhPrev, outPh;
    std::vector<char> isPeak;
    std::vector<std::complex<double>> X, Y, C, tw;
    std::vector<int> rev, peaks, prevPeaks, newPeaks;
    std::vector<double> prevPeakPh, newPeakPh;
    std::vector<float> inF, outAcc, dry[2], decBuf;
    long inPos = 0, dwr = 0; int hopCnt = 0, outRd = 0, dpos = 0;
    int dec = 4, decPos = 0, decCnt = 0, detCnt = 0; float decAcc = 0.0f;
    double period = 480.0; bool voiced = false;
    double mh[16] {}; int mhPos = 0;
    float pSt = 0, fSt = 0; int md = 0; bool lk = false;
    double curMidi = -1.0, alphaPrev = 1.0; bool firstFrame = true;
    float dcX = 0.0f, dcY = 0.0f;
};
} // namespace sm
