#pragma once
#include "ModuleBase.h"
#include <cmath>
#include <vector>
#include <array>

namespace sm
{
/** TALENT: classic Auto-Tune (Access 10) style pitch correction, fitted to measurements of Auto-Tune Access 10.6.

    Measured Access behaviour (synthetic sung vowels, Chromatic / Major / Minor):
      - target = nearest enabled scale note, boundaries at the midpoints, no hysteresis.
      - correction glides to the target like a first-order lag:  Slow ~100 ms, Medium ~45 ms, Fast ~ immediate.
        Retune Speed here is continuous 0..100 (0 = Slow, 50 = Medium, 100 = Fast).
      - Humanize (Off / Min / Max = 0 / 50 / 100 here): slower correction on the sustained part of held notes.
      - Tracking Normal / Choosy: how readily breathy or noisy input is treated as pitched.
    Engine (the classic Auto-Tune approach, robust on real voices):
      - YIN pitch detector on a 2x decimated copy, voicing hysteresis, octave-jump guard; the pitch track is
        time-aligned with the audio being output.
      - pitch shift = resampling read head; when the head drifts by a period it jumps by whole pitch periods
        (correlation-refined, short crossfade), so the waveform stays continuous. Unvoiced sounds pass untouched.
    Scales include modes, pentatonics, exotic scales and two quarter-tone maqams. */
class Talent : public Module
{
public:
    static constexpr int numScales = 23;

    explicit Talent (juce::AudioProcessorValueTreeState& s) : Module (s, "autotune")
    {
        key = p ("key"); scale = p ("scale"); speed = p ("speed"); humanize = p ("humanize");
        tracking = p ("tracking"); input = p ("input");
    }

    int getLatencySamples() const override { return D0; }

    void prepare (double sr, int maxBlock, int numCh) override
    {
        Module::prepare (sr, maxBlock, numCh);
        dec = juce::jmax (1, (int) std::lround (sr / 24000.0));
        fd = sr / dec;
        D0 = (int) std::lround (0.040 * sr);
        hop = juce::jmax (64, (int) std::lround (0.0053 * sr));
        int n = 1; while (n < (int) (0.25 * sr)) n <<= 1;
        buf.assign ((size_t) n, 0.0f); mask = n - 1;
        dbuf.assign (4096, 0.0f);
        // decimation LP: 2 biquads (Butterworth 4th order) at 0.42 * fd / 2
        const double fc = 0.42 * fd * 0.5, w = juce::MathConstants<double>::twoPi * fc / sr, c = std::cos (w);
        const double q[2] { 0.5411961, 1.3065630 };
        for (int k = 0; k < 2; ++k)
        {
            const double al = std::sin (w) / (2.0 * q[k]), a0 = 1.0 + al;
            lp[k] = { (1 - c) * 0.5 / a0, (1 - c) / a0, (1 - c) * 0.5 / a0, -2 * c / a0, (1 - al) / a0, 0, 0 };
        }
        work.assign (2048, 0.0f); dif.assign (1024, 0.0);
        reset();
    }

    void reset() override
    {
        std::fill (buf.begin(), buf.end(), 0.0f); std::fill (dbuf.begin(), dbuf.end(), 0.0f);
        for (auto& b : lp) b.z1 = b.z2 = 0;
        wp = 0; rp = -(double) D0; xf = 0; xfLen = 1; rpB = 0;
        dpos = 0; dcnt = 0; hopCnt = 0;
        qN = 0; qHead = 0; cur = {};
        c = 0; target = -1000; noteT = 0; vMiss = 0; lastMidi = -1; pend = -1; pendCnt = 0;
        hist[0] = hist[1] = hist[2] = -1;
        meterX.store (-1.0f); meterY.store (0.0f);
    }

    void process (juce::AudioBuffer<float>& b) override
    {
        const int n = b.getNumSamples(), nch = juce::jmin (2, b.getNumChannels());
        float* L = b.getWritePointer (0);
        float* R = nch > 1 ? b.getWritePointer (1) : nullptr;

        static const double rng[4][2] { { 140.0, 1100.0 }, { 70.0, 800.0 }, { 48.0, 420.0 }, { 45.0, 1100.0 } };
        const int it = juce::jlimit (0, 3, (int) std::lround (input->load()));
        fMin = rng[it][0]; fMax = rng[it][1];
        thr = tracking->load() > 0.5f ? 0.12 : 0.20;
        const double v = juce::jlimit (0.0f, 100.0f, speed->load());
        // Slow 100 ms -> Medium 45 ms -> Fast 2 ms (log interpolation between the measured points)
        tauBase = v <= 50.0 ? 0.100 * std::pow (0.45, v / 50.0) : 0.045 * std::pow (2.0 / 45.0, (v - 50.0) / 50.0);
        hum = juce::jlimit (0.0f, 100.0f, humanize->load()) / 100.0;
        keyI = juce::jlimit (0, 11, (int) std::lround (key->load()));
        scI = juce::jlimit (0, numScales - 1, (int) std::lround (scale->load()));

        for (int i = 0; i < n; ++i)
        {
            const float xL = L[i], xR = R ? R[i] : xL, x = 0.5f * (xL + xR);
            buf[(size_t) (wp & mask)] = x;
            // ---- decimated copy for the detector ----
            double d = x;
            for (auto& f : lp) d = f.tick (d);
            if (++dcnt >= dec) { dcnt = 0; dbuf[(size_t) (dpos & 4095)] = (float) d; ++dpos; }
            if (++hopCnt >= hop) { hopCnt = 0; detect(); }
            ++wp;

            // ---- pitch track aligned with the output time ----
            const double tOut = (double) wp - D0;
            while (qN > 0 && que[(size_t) qHead].t <= tOut) { cur = que[(size_t) qHead]; qHead = (qHead + 1) % qCap; --qN; }
            double mIn = cur.voiced ? cur.midi : -1.0;
            if (cur.voiced && qN > 0 && que[(size_t) qHead].voiced)
            {   // interpolate towards the next detection
                const auto& nx = que[(size_t) qHead];
                const double fr = juce::jlimit (0.0, 1.0, (tOut - cur.t) / juce::jmax (1.0, nx.t - cur.t));
                mIn = cur.midi + fr * (nx.midi - cur.midi);
            }

            // ---- correction ----
            double want = 0.0, tau = 0.020;
            if (mIn > 0.0)
            {
                const double tg = nearest (mIn);
                if (std::abs (tg - target) > 1e-6) { if (target > -100) c = 0.0; target = tg; noteT = 0.0; } else noteT += 1.0 / sampleRate;   // new note: start from the sung pitch (as Access does)
                want = target - mIn;
                const double ramp = juce::jlimit (0.0, 1.0, (noteT - 0.15) / 0.2);
                tau = tauBase * (1.0 + 4.0 * hum * ramp) + 0.06 * hum * ramp;
            }
            else { target = -1000; noteT = 0.0; }
            c += (want - c) * (1.0 - std::exp (-1.0 / (juce::jmax (tau, 0.0005) * sampleRate)));
            const double ratio = std::pow (2.0, c / 12.0);

            // ---- resampling read head with period-synchronous jumps ----
            rp += ratio;
            if (xf > 0) rpB += ratio;
            const double dist = (double) wp - rp;
            const double P = cur.voiced ? cur.period : 0.010 * sampleRate;
            if (xf == 0 && (dist < D0 - P || dist > D0 + P))
            {
                int k = (int) std::lround ((dist - D0) / P); if (k == 0) k = dist > D0 ? 1 : -1;
                double J = k * P;                                     // move the head by whole periods
                if (cur.voiced) J += refine (rp, J, P);
                rpB = rp + J;
                if ((double) wp - rpB < 4.0) rpB = (double) wp - 4.0 - P;
                xfLen = (int) juce::jlimit (0.003 * sampleRate, 0.012 * sampleRate, P);
                xf = xfLen;
            }
            float y = read (rp);
            if (xf > 0)
            {
                const float g = (float) xf / (float) xfLen;            // 1 -> 0
                y = g * y + (1.0f - g) * read (rpB);
                if (--xf == 0) rp = rpB;
            }
            L[i] = y; if (R) R[i] = y;
        }
        meterX.store (target > -100 ? (float) target : -1.0f);
        meterY.store ((float) (c * 100.0));
    }

private:
    struct BQ { double b0, b1, b2, a1, a2, z1, z2; double tick (double x) { const double y = b0 * x + z1; z1 = b1 * x - a1 * y + z2; z2 = b2 * x - a2 * y; return y; } };
    struct Det { double t = 0, midi = -1, period = 480; bool voiced = false; };

    float read (double pos) const
    {
        const double f = std::floor (pos); const float t = (float) (pos - f); const long i = (long) f;
        const float y0 = buf[(size_t) ((i - 1) & mask)], y1 = buf[(size_t) (i & mask)], y2 = buf[(size_t) ((i + 1) & mask)], y3 = buf[(size_t) ((i + 2) & mask)];
        const float a = 0.5f * (y3 - y0) + 1.5f * (y1 - y2), bq = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3, cq = 0.5f * (y2 - y0);
        return ((a * t + bq) * t + cq) * t + y1;
    }

    /** best small offset (+-P/4) for a jump of J samples: maximise the normalised correlation of the two heads. */
    double refine (double pos, double J, double P) const
    {
        const int N = (int) juce::jmin (P, 0.012 * sampleRate), R = (int) (P / 4);
        double best = -2.0; int bo = 0;
        for (int o = -R; o <= R; o += 2)
        {
            double sxy = 0, sxx = 1e-12, syy = 1e-12;
            for (int k = 0; k < N; k += 2)
            {
                const float a = buf[(size_t) (((long) pos + k) & mask)], bb = buf[(size_t) (((long) (pos + J) + o + k) & mask)];
                sxy += a * bb; sxx += a * a; syy += bb * bb;
            }
            const double r = sxy / std::sqrt (sxx * syy);
            if (r > best) { best = r; bo = o; }
        }
        return bo;
    }

    double nearest (double m) const
    {
        static const double sc[numScales][13] {
            { 0, 2, 4, 5, 7, 9, 11, -1 },             // Major
            { 0, 2, 3, 5, 7, 8, 10, -1 },             // Minor
            { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, -1 },   // Chromatic
            { 0, 2, 3, 5, 7, 8, 11, -1 },             // Harmonic minor
            { 0, 2, 3, 5, 7, 9, 11, -1 },             // Melodic minor
            { 0, 2, 3, 5, 7, 9, 10, -1 },             // Dorian
            { 0, 1, 3, 5, 7, 8, 10, -1 },             // Phrygian
            { 0, 2, 4, 6, 7, 9, 11, -1 },             // Lydian
            { 0, 2, 4, 5, 7, 9, 10, -1 },             // Mixolydian
            { 0, 1, 3, 5, 6, 8, 10, -1 },             // Locrian
            { 0, 2, 4, 7, 9, -1 },                    // Pentatonic major
            { 0, 3, 5, 7, 10, -1 },                   // Pentatonic minor
            { 0, 3, 5, 6, 7, 10, -1 },                // Blues
            { 0, 1, 4, 5, 7, 8, 10, -1 },             // Phrygian dominant (Hijaz)
            { 0, 1, 4, 5, 7, 8, 11, -1 },             // Double harmonic (Byzantine)
            { 0, 2, 3, 6, 7, 8, 11, -1 },             // Hungarian minor
            { 0, 2, 3, 7, 8, -1 },                    // Hirajoshi
            { 0, 1, 5, 7, 10, -1 },                   // In-sen
            { 0, 1, 3, 7, 8, -1 },                    // Pelog (12-TET approximation)
            { 0, 2, 4, 6, 8, 10, -1 },                // Whole tone
            { 0, 1, 3, 4, 6, 7, 9, 10, -1 },          // Diminished (half-whole)
            { 0, 2, 3.5, 5, 7, 9, 10.5, -1 },         // Maqam Rast (quarter tones)
            { 0, 1.5, 3, 5, 7, 8, 10, -1 } };         // Maqam Bayati (quarter tones)
        const double rel = m - keyI;
        const double oct = std::floor (rel / 12.0);
        double best = 0, bd = 1e9;
        for (int o = -1; o <= 1; ++o)
            for (int q = 0; q < 13 && sc[scI][q] >= 0; ++q)
            {
                const double cand = (oct + o) * 12.0 + sc[scI][q];
                const double dd = std::abs (cand - rel) - (std::abs (cand + keyI - target) < 1e-6 ? 0.03 : 0.0);   // tiny hysteresis
                if (dd < bd) { bd = dd; best = cand; }
            }
        return best + keyI;
    }

    /** YIN on the decimated buffer; pushes a time-stamped result into the queue. */
    void detect()
    {
        const int lmin = juce::jmax (2, (int) std::floor (fd / fMax)), lmax = juce::jmin (900, (int) std::ceil (fd / fMin));
        const int W = juce::jlimit (240, 700, (int) std::lround (fd * 0.022));
        const int span = W + lmax + 2;
        if (dpos < span) return;
        for (int k = 0; k < span; ++k) work[(size_t) k] = dbuf[(size_t) ((dpos - span + k) & 4095)];
        double e0 = 0; for (int k = 0; k < W; ++k) e0 += (double) work[(size_t) k] * work[(size_t) k];
        Det r;
        const double rms = std::sqrt (e0 / W);
        int best = -1; double bestV = 1.0;
        if (rms > 1.5e-3)
        {
            double run = 0; dif[0] = 1.0;
            for (int l = 1; l <= lmax; ++l)
            {
                double s = 0; const float* a = work.data(); const float* bb = work.data() + l;
                for (int k = 0; k < W; ++k) { const double dd = a[k] - bb[k]; s += dd * dd; }
                run += s; dif[(size_t) l] = run > 0 ? s * l / run : 1.0;
            }
            for (int l = lmin; l < lmax; ++l)
                if (dif[(size_t) l] < thr && dif[(size_t) l] <= dif[(size_t) l + 1]) { best = l; bestV = dif[(size_t) l]; break; }
            if (best < 0)
            {   // no dip under the threshold: accept the global minimum only if clearly periodic and we were voiced
                for (int l = lmin; l < lmax; ++l) if (dif[(size_t) l] < bestV) { bestV = dif[(size_t) l]; best = l; }
                if (! (bestV < thr * 1.8 && lastMidi > 0)) best = -1;
            }
        }
        // time of the analysed audio (input-sample clock): centre of the window plus half the lag
        const double tDet = (double) wp - (double) (span - W / 2 - (best > 0 ? best / 2 : 0)) * dec;
        if (best > 0)
        {
            const double a = dif[(size_t) best - 1], bv = dif[(size_t) best], cc = dif[(size_t) best + 1], den = a - 2 * bv + cc;
            const double lag = best + (den != 0 ? 0.5 * (a - cc) / den : 0.0);
            double m = 69.0 + 12.0 * std::log2 (fd / lag / 440.0);
            // octave-jump guard: a jump of more than 9 semitones must repeat before it is accepted
            if (lastMidi > 0 && std::abs (m - lastMidi) > 9.0)
            {
                if (pend > 0 && std::abs (m - pend) < 1.0 && ++pendCnt >= 2) { lastMidi = m; pend = -1; pendCnt = 0; }
                else { if (pend < 0 || std::abs (m - pend) >= 1.0) { pend = m; pendCnt = 1; } m = lastMidi; }
            }
            else { lastMidi = m; pend = -1; pendCnt = 0; }
            // median of 3
            hist[0] = hist[1]; hist[1] = hist[2]; hist[2] = m;
            double med = m;
            if (hist[0] > 0 && hist[1] > 0) med = std::max (std::min (hist[0], hist[1]), std::min (std::max (hist[0], hist[1]), hist[2]));
            r.voiced = true; r.midi = med; r.period = sampleRate / (440.0 * std::pow (2.0, (med - 69.0) / 12.0));
            vMiss = 0;
        }
        else if (lastMidi > 0 && ++vMiss <= 2)
        {   // short drop-out: hold the last pitch
            r.voiced = true; r.midi = hist[2] > 0 ? hist[2] : lastMidi; r.period = sampleRate / (440.0 * std::pow (2.0, (r.midi - 69.0) / 12.0));
        }
        else { lastMidi = -1; hist[0] = hist[1] = hist[2] = -1; pend = -1; }
        r.t = tDet;
        if (qN < qCap) { que[(size_t) ((qHead + qN) % qCap)] = r; ++qN; }
    }

    std::atomic<float> *key {}, *scale {}, *speed {}, *humanize {}, *tracking {}, *input {};
    std::vector<float> buf, dbuf, work; std::vector<double> dif;
    int mask = 0, dec = 2, D0 = 1920, hop = 256, hopCnt = 0, dcnt = 0;
    long wp = 0, dpos = 0;
    double fd = 24000.0, rp = 0, rpB = 0; int xf = 0, xfLen = 1;
    std::array<BQ, 2> lp {};
    static constexpr int qCap = 64;
    std::array<Det, qCap> que {}; int qN = 0, qHead = 0; Det cur;
    double c = 0, target = -1000, noteT = 0, tauBase = 0.01, hum = 0, thr = 0.12, fMin = 70, fMax = 800;
    int keyI = 0, scI = 0, vMiss = 0, pendCnt = 0; double lastMidi = -1, pend = -1, hist[3] { -1, -1, -1 };
};
} // namespace sm
