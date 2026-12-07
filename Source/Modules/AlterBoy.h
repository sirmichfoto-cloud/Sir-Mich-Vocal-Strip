#pragma once
#include "ModuleBase.h"
#include "AlterBoyData.h"
#include <cmath>
#include <vector>

namespace sm
{
/** Monophonic pitch + formant shifter, fitted to Soundtoys Little AlterBoy.

    Measured behaviour reproduced:
      - Transpose: exact semitone pitch shift with formants kept (TD-PSOLA: pitch-synchronous grains,
        two periods long, re-spaced at the new period).
      - Formant: spectral envelope scaled by 2^(F/12) (each grain resampled), independent of pitch;
        Link adds the pitch shift to the formant shift (chipmunk / monster).
      - Quantize: output pitch = nearest semitone of (input + Pitch), moving between notes in ~15 ms.
      - Robot: monotone at C4 (261.63 Hz) + Pitch.
      - Drive: asymmetric saturator (2nd harmonic dominant), input gain ~1.7 dB per step.
    Latency: 2048 samples at 48 kHz (scaled with the rate), reported to the host. */
class AlterBoy : public Module
{
public:
    explicit AlterBoy (juce::AudioProcessorValueTreeState& s) : Module (s, "formant")
    {
        pitch = p ("pitch"); link = p ("link"); formant = p ("formant"); mode = p ("mode");
        drive = p ("drive"); mix = p ("mix"); out = p ("out");
    }

protected:
    /** For derived pitch correctors (TALENT): same PSOLA engine, the output pitch comes from tuneMidi(). */
    AlterBoy (juce::AudioProcessorValueTreeState& s, const char* id) : Module (s, id) { tuneMode = true; }
    virtual double tuneMidi (double midiIn) { return midiIn; }       // called once per detector hop, in input-time order
    virtual void tuneUnvoiced() {}
    double fMin = 70.0, fMax = 1000.0;
    bool tuneMode = false;

public:

    void prepare (double sr, int maxBlock, int numCh) override
    {
        Module::prepare (sr, maxBlock, numCh);
        lat = (int) std::lround (2048.0 * sr / 48000.0);
        N = 1; while (N < 4 * lat + 8192) N <<= 1;
        inBuf.assign ((size_t) N, 0.0f); outBuf.assign ((size_t) N, 0.0f);
        for (auto& d : dry) d.assign ((size_t) N, 0.0f);
        dec = juce::jmax (1, (int) std::lround (sr / 12000.0));
        ahead = 1300.0 * sr / 48000.0;
        decBuf.assign (4096, 0.0f);
        reset();
    }

    void reset() override
    {
        std::fill (inBuf.begin(), inBuf.end(), 0.0f); std::fill (outBuf.begin(), outBuf.end(), 0.0f);
        for (auto& d : dry) std::fill (d.begin(), d.end(), 0.0f);
        std::fill (decBuf.begin(), decBuf.end(), 0.0f);
        wpos = 0; nextSyn = ahead; lastAna = -1.0; period = 0.01 * sampleRate; voiced = false;
        histPos = 0; tunedRatio = rSm = 1.0; tunedVoiced = false; std::fill (std::begin (hist), std::end (hist), -1.0);
        decPos = 0; decAcc = 0.0f; decCnt = 0; hopCnt = 0; curMidi = -1.0; lpState = 0.0f; dcX = dcY = 0.0f;
    }

    int getLatencySamples() const override { return lat; }

    void process (juce::AudioBuffer<float>& buffer) override
    {
        const int n = buffer.getNumSamples(), nch = juce::jmin (2, buffer.getNumChannels());
        const float pSt = tuneMode ? 0.0f : juce::jlimit (-12.0f, 12.0f, pitch->load());
        const float fSt = tuneMode ? 0.0f : juce::jlimit (-12.0f, 12.0f, formant->load());
        const int md = tuneMode ? 0 : juce::jlimit (0, 2, (int) std::lround (mode->load()));
        const bool lk = tuneMode ? false : link->load() > 0.5f;
        const float wet = tuneMode ? 1.0f : juce::jlimit (0.0f, 1.0f, mix->load() * 0.01f);
        const float dr = tuneMode ? -1.0f : juce::jlimit (0.0f, 10.0f, drive->load());
        const float og = tuneMode ? 1.0f : juce::Decibels::decibelsToGain (out->load());
        const int mask = N - 1;
        const double sr = sampleRate;
        const double qAlpha = 1.0 - std::exp (-1.0 / (0.0035 * sr));
        const bool shiftActive = tuneMode || std::abs (pSt) > 0.001f || std::abs (fSt) > 0.001f || md != 0 || lk;
        const int histLag = juce::jmax (0, (int) std::lround ((lat - 0.0373 * sr) / 256.0));

        float* L = buffer.getWritePointer (0);
        float* R = nch > 1 ? buffer.getWritePointer (1) : L;
        for (int i = 0; i < n; ++i)
        {
            const float xl = L[i], xr = R[i];
            const float x = 0.5f * (xl + xr);
            inBuf[(size_t) (wpos & mask)] = x;
            dry[0][(size_t) (wpos & mask)] = xl; dry[1][(size_t) (wpos & mask)] = xr;

            // decimated copy for the pitch detector (simple box anti-alias, detector only)
            decAcc += x; if (++decCnt == dec) { decBuf[(size_t) (decPos & 4095)] = decAcc / dec; ++decPos; decAcc = 0.0f; decCnt = 0; }
            if (++hopCnt >= 256)
            {
                hopCnt = 0; detect();
                if (tuneMode)
                {   // the detector looks at the newest audio, the grains are lat samples old: the pitch track is delayed by ~1 hop (best fit in tests)
                    hist[(size_t) (histPos & 63)] = voiced ? 69.0 + 12.0 * std::log2 (sr / period / 440.0) : -1.0; histP[(size_t) (histPos & 63)] = period; ++histPos;
                    const double mIn = histPos > histLag ? hist[(size_t) ((histPos - 1 - histLag) & 63)] : -1.0;
                    if (mIn > 0.0) { tunedRatio = std::pow (2.0, (tuneMidi (mIn) - mIn) / 12.0); tunedP = hist[(size_t) ((histPos - 1 - histLag) & 63)] > 0.0 ? histP[(size_t) ((histPos - 1 - histLag) & 63)] : period; tunedVoiced = true; }
                    else { tuneUnvoiced(); tunedRatio = 1.0; tunedVoiced = false; }
                }
            }

            // target ratio
            double ratio = std::pow (2.0, pSt / 12.0);
            if (voiced && md > 0)
            {
                const double fin = sr / period;
                const double midiIn = 69.0 + 12.0 * std::log2 (fin / 440.0);
                double target = md == 1 ? std::round (midiIn + pSt) : 60.0 + pSt;
                if (curMidi < 0.0) curMidi = target;
                curMidi += qAlpha * (target - curMidi);
                ratio = std::pow (2.0, (curMidi - midiIn) / 12.0);
            }
            else if (md > 0) curMidi = -1.0;
            if (tuneMode) { rSm += 0.25 * (tunedRatio - rSm); ratio = rSm; }
            const double beta = std::pow (2.0, (fSt + (lk ? 12.0 * std::log2 (ratio) : 0.0)) / 12.0);

            // synthesis epochs (output time), each takes the grain around the matching input time
            const double tOut = (double) wpos;
            while (shiftActive && nextSyn <= tOut + ahead)
            {
                const bool vc = tuneMode ? tunedVoiced : voiced;
                const double P = vc ? (tuneMode ? tunedP : period) : 0.01 * sr;
                const double tIn = nextSyn - lat;                       // input time this output epoch represents
                // analysis epoch: pitch-synchronous grid locked to the last analysis epoch
                if (lastAna < 0.0 || tIn - lastAna > 4.0 * P || tIn < lastAna - 4.0 * P) lastAna = tIn;
                while (lastAna + P <= tIn) lastAna += P;
                while (lastAna > tIn) lastAna -= P;
                double ta = (tIn - lastAna < 0.5 * P) ? lastAna : lastAna + P;
                if (vc) { ta = pitchMark (ta, P, mask); if (ta <= tIn) lastAna = ta; }
                addGrain (ta, nextSyn, P, beta, mask);
                const double Pout = vc ? P / ratio : P;
                nextSyn += juce::jmax (16.0, Pout);
            }

            // output sample (written lat samples ago)
            float y;
            if (shiftActive) { const size_t o = (size_t) (wpos & mask); y = outBuf[o] * gainComp (ratio, beta); outBuf[o] = 0.0f; }
            else y = inBuf[(size_t) ((wpos - lat) & mask)];
            if (dr >= 0.0f) y = shape (y, dr);
            const float dl = dry[0][(size_t) ((wpos - lat) & mask)], drr = dry[1][(size_t) ((wpos - lat) & mask)];
            L[i] = og * (dl + (y - dl) * wet);
            if (nch > 1) R[i] = og * (drr + (y - drr) * wet);
            ++wpos;
            if (!shiftActive) nextSyn = (double) wpos + ahead;
        }
    }

private:
    /** YIN on the decimated signal (50..1000 Hz). */
    void detect()
    {
        const int W = 400;
        const int maxLag = juce::jlimit (16, 300, (int) std::ceil (sampleRate / dec / fMin)), minLag = juce::jmax (6, (int) std::floor (sampleRate / dec / fMax));
        if (decPos < W + maxLag + 2) return;
        static thread_local std::vector<float> d; d.assign ((size_t) maxLag + 1, 0.0f);
        const int start = decPos - W - maxLag;
        double e = 0.0;
        for (int k = 0; k < W; ++k) { const float v = decBuf[(size_t) ((start + maxLag + k) & 4095)]; e += v * v; }
        if (e / W < 1.0e-7) { voiced = false; return; }
        float run = 0.0f; int best = -1;
        d[0] = 1.0f;
        for (int tau = 1; tau <= maxLag; ++tau)
        {
            float s = 0.0f;
            for (int k = 0; k < W; ++k)
            {
                const float a = decBuf[(size_t) ((start + maxLag + k) & 4095)], b = decBuf[(size_t) ((start + maxLag + k - tau) & 4095)];
                s += (a - b) * (a - b);
            }
            run += s; d[(size_t) tau] = run > 0.0f ? s * tau / run : 1.0f;
            if (best < 0 && tau >= minLag && d[(size_t) tau] < 0.15f)
            {
                while (tau + 1 <= maxLag) { /* walk to the local minimum */
                    float s2 = 0.0f;
                    for (int k = 0; k < W; ++k) { const float a = decBuf[(size_t) ((start + maxLag + k) & 4095)], b = decBuf[(size_t) ((start + maxLag + k - tau - 1) & 4095)]; s2 += (a - b) * (a - b); }
                    const float dn = (run + s2) > 0.0f ? s2 * (tau + 1) / (run + s2) : 1.0f;
                    if (dn >= d[(size_t) tau]) break;
                    ++tau; run += s2; d[(size_t) tau] = dn;
                }
                best = tau; break;
            }
        }
        if (best < 0) { voiced = false; return; }
        double t = best;
        if (best > 1 && best < maxLag)
        {
            // parabolic refinement on the raw difference around best
            auto df = [&] (int tau) { float s = 0.0f; for (int k = 0; k < W; ++k) { const float a = decBuf[(size_t) ((start + maxLag + k) & 4095)], b = decBuf[(size_t) ((start + maxLag + k - tau) & 4095)]; s += (a - b) * (a - b); } return (double) s; };
            const double a = df (best - 1), b = df (best), c = df (best + 1), den = a - 2 * b + c;
            if (den > 0) t += juce::jlimit (-0.5, 0.5, 0.5 * (a - c) / den);
        }
        const double P = t * dec;
        period = voiced ? 0.5 * period + 0.5 * P : P;
        voiced = true;
    }

    /** Snap an analysis epoch to the strongest (smoothed) peak within +/- P/4: grains centred on glottal pulses. */
    double pitchMark (double ta, double P, int mask) const
    {
        const int r = (int) (0.25 * P), c0 = (int) std::lround (ta), sm = juce::jmax (2, (int) (0.0005 * sampleRate));
        double best = -1.0; int bi = c0;
        for (int k = -r; k <= r; ++k)
        {
            double e = 0.0;
            for (int j = -sm; j <= sm; ++j) { const float v = inBuf[(size_t) ((c0 + k + j) & mask)]; e += v * v; }
            if (e > best) { best = e; bi = c0 + k; }
        }
        return (double) bi;
    }

    /** Hann grain, 2 periods long, centred on input time ta, resampled by beta (formant), added at output time ts. */
    void addGrain (double ta, double ts, double P, double beta, int mask)
    {
        const double halfOut = P / beta;                  // grain half-length after formant scaling
        const int h = (int) std::ceil (halfOut);
        for (int k = -h; k <= h; ++k)
        {
            const double u = k / halfOut; if (u <= -1.0 || u >= 1.0) continue;
            const double w = 0.5 + 0.5 * std::cos (juce::MathConstants<double>::pi * u);
            const double rp = ta + k * beta;
            const double fl = std::floor (rp); const int i0 = (int) fl; const float fr = (float) (rp - fl);
            const float a = inBuf[(size_t) (i0 & mask)], b = inBuf[(size_t) ((i0 + 1) & mask)];
            const int op = (int) std::lround (ts) + k;
            outBuf[(size_t) (op & mask)] += (float) w * (a + fr * (b - a));
        }
    }

    /** Level behaviour measured on Little AlterBoy (partly compensated overlap-add). */
    static float gainComp (double ratio, double beta)
    {
        juce::ignoreUnused (ratio, beta);
        return 1.0f;      // Little AlterBoy does not normalise the overlap-add: pitch down / formant up get quieter (measured)
    }

    /** Drive: measured static curves at Drive 0 / 2.5 / 5 / 10 (asymmetric, 2nd harmonic dominant), crossfaded in between. */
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
        const float y = v - dcX + 0.9995f * dcY; dcX = v; dcY = y;      // asymmetric curve: keep the output DC-free
        return y;
    }

    std::atomic<float> *pitch {}, *link {}, *formant {}, *mode {}, *drive {}, *mix {}, *out {};
    double hist[64] {}, histP[64] {}, tunedP = 480.0; int histPos = 0; double tunedRatio = 1.0, rSm = 1.0; bool tunedVoiced = false;
    std::vector<float> inBuf, outBuf, dry[2], decBuf;
    int N = 1, lat = 2048, wpos = 0, dec = 4, decPos = 0, decCnt = 0, hopCnt = 0;
    float decAcc = 0.0f, lpState = 0.0f, dcX = 0.0f, dcY = 0.0f;
    double ahead = 1300.0, nextSyn = 0.0, lastAna = -1.0, period = 480.0, curMidi = -1.0;
    bool voiced = false;
};
} // namespace sm
