#pragma once
#include <vector>
#include <array>
#include <cmath>
#include <cstdint>
#include <algorithm>

namespace sm
{
/** "M7"-style true-stereo algorithmic reverb, built from the published description of the Bricasti Model 7:
    three engines — a dense early reverb (selectable patterns), a late decay tail, and a separate very-low-frequency
    early reverb (< 80 Hz) — with the M7 parameter set: Reverb Time (0.2-30 s), Size, Pre Delay, Diffusion, Density,
    Modulation, Roll Off, HF / LF RT multiply (0.2-4x) with crossovers, VLF cut, Early/Reverb balance, Early Roll Off
    and Early Select. Our own DSP; not derived from Bricasti code or impulse responses. */
class M7Engine
{
public:
    struct Params
    {
        float rt = 2.0f, size = 60, pre = 20, diff = 70, dens = 70, mod = 30, roll = 9000,
              hfm = 0.6f, hfx = 4000, lfm = 1.2f, lfx = 400, bal = 0, erRoll = 8000; int erSel = 0; bool vlfCut = false;
    };

    void prepare (double sr)
    {
        fs = (float) sr;
        preD.assign (2, std::vector<float> ((size_t) (0.5f * fs) + 8, 0.0f));
        erBuf.assign (2, std::vector<float> ((size_t) (0.25f * fs) + 8, 0.0f));
        vlfBuf.assign ((size_t) (0.4f * fs) + 8, 0.0f);
        for (int k = 0; k < N; ++k) line[(size_t) k].assign ((size_t) (0.25f * fs) + 64, 0.0f);
        static const float inAp[4] { 3.1f, 4.7f, 7.3f, 11.9f };
        for (int c = 0; c < 2; ++c) for (int k = 0; k < 4; ++k) { apIn[c][(size_t) k].init ((int) (inAp[k] * (c ? 1.07f : 1.0f) * 1e-3f * fs)); }
        static const float erAp[3] { 2.3f, 3.9f, 5.7f };
        for (int c = 0; c < 2; ++c) for (int k = 0; k < 3; ++k) apEr[c][(size_t) k].init ((int) (erAp[k] * (c ? 1.11f : 1.0f) * 1e-3f * fs));
        for (int k = 0; k < N; ++k) apLoop[(size_t) k].init ((int) ((1.7f + 0.61f * (float) k) * 1e-3f * fs));
        buildPatterns();
        reset();
    }

    void reset()
    {
        for (auto& v : preD) std::fill (v.begin(), v.end(), 0.0f);
        for (auto& v : erBuf) std::fill (v.begin(), v.end(), 0.0f);
        std::fill (vlfBuf.begin(), vlfBuf.end(), 0.0f);
        for (auto& l : line) std::fill (l.begin(), l.end(), 0.0f);
        for (auto& c : apIn) for (auto& a : c) a.clear();
        for (auto& c : apEr) for (auto& a : c) a.clear();
        for (auto& a : apLoop) a.clear();
        lw.fill (0); lpS.fill (0); hpS.fill (0); dmp.fill (0); modPh.fill (0);
        wPre = wEr = wVlf = 0; for (auto& s : st) s = 0;
        lastKey = -1;
    }

    /** Processes x (L,R) in place to the wet signal only. */
    void process (float* L, float* R, int n, const Params& P)
    {
        configure (P);
        const int preN = std::max (1, std::min ((int) preD[0].size() - 2, (int) (P.pre * 1e-3f * fs)));
        const float apG = 0.35f + 0.4f * (P.diff * 0.01f);
        const float loopApG = 0.15f + 0.5f * (P.dens * 0.01f);
        const float modDepth = (0.0f + 0.0035f * P.mod * 0.01f) * fs * 0.25f;   // up to ~0.9 ms
        const float erG = P.bal <= 0 ? 1.0f : std::pow (10.0f, -P.bal / 20.0f * 1.5f);
        const float lateG = P.bal >= 0 ? 1.0f : std::pow (10.0f, P.bal / 20.0f * 1.5f);
        for (int i = 0; i < n; ++i)
        {
            const float xl = L[i], xr = R[i];
            // pre-delay
            const int N0 = (int) preD[0].size();
            preD[0][(size_t) wPre] = xl; preD[1][(size_t) wPre] = xr;
            int r = wPre - preN; if (r < 0) r += N0;
            const float pl = preD[0][(size_t) r], pr = preD[1][(size_t) r];
            if (++wPre >= N0) wPre = 0;

            // ---- early reverb: pattern taps + short diffusion, per channel (true stereo: each side reads both inputs)
            const int NE = (int) erBuf[0].size();
            erBuf[0][(size_t) wEr] = pl; erBuf[1][(size_t) wEr] = pr;
            float el = 0, er = 0;
            for (const auto& t : taps)
            {
                int q = wEr - t.d; if (q < 0) q += NE;
                const float s = erBuf[(size_t) t.src][(size_t) q] * t.g;
                if (t.out == 0) el += s; else er += s;
            }
            if (++wEr >= NE) wEr = 0;
            for (int k = 0; k < 3; ++k) { el = apEr[0][(size_t) k].process (el, 0.55f); er = apEr[1][(size_t) k].process (er, 0.55f); }
            st[0] += erLpA * (el - st[0]); st[1] += erLpA * (er - st[1]); el = st[0]; er = st[1];

            // ---- VLF early reverb (< 80 Hz): a few long, strong reflections of the low end
            const float lowIn = 0.5f * (pl + pr);
            st[2] += vlfA * (lowIn - st[2]);
            const int NV = (int) vlfBuf.size();
            vlfBuf[(size_t) wVlf] = st[2];
            float vlf = 0;
            for (int k = 0; k < 4; ++k) { int q = wVlf - vlfTap[k]; if (q < 0) q += NV; vlf += vlfBuf[(size_t) q] * vlfGain[k]; }
            if (++wVlf >= NV) wVlf = 0;
            if (P.vlfCut) vlf = 0;

            // ---- late tail: input diffusion -> 16-line FDN with in-loop allpasses, modulation, 3-band decay
            float il = pl, ir = pr;
            for (int k = 0; k < 4; ++k) { il = apIn[0][(size_t) k].process (il, apG); ir = apIn[1][(size_t) k].process (ir, apG); }
            float o[N];
            for (int k = 0; k < N; ++k)
            {
                const auto K = (size_t) k;
                modPh[K] += modRate[K]; if (modPh[K] > 1) modPh[K] -= 1;
                const float d = (float) len[K] + modDepth * std::sin (6.2831853f * modPh[K]);
                const int NL = (int) line[K].size();
                float rp = (float) lw[K] - d; while (rp < 0) rp += (float) NL;
                const int i0 = (int) rp; const float fr = rp - (float) i0;
                float y = line[K][(size_t) i0] + fr * (line[K][(size_t) ((i0 + 1) % NL)] - line[K][(size_t) i0]);
                // frequency dependent decay: low / mid / high gains split by one-pole crossovers
                lpS[K] += lfA * (y - lpS[K]);
                hpS[K] += hfA * (y - hpS[K]);
                const float low = lpS[K], high = y - hpS[K], midb = y - low - high;
                y = gLo[K] * low + gMid[K] * midb + gHi[K] * high;
                dmp[K] += rollA * (y - dmp[K]); y = dmp[K];
                o[k] = apLoop[K].process (y, loopApG);
            }
            // 16x16 Hadamard mix
            float h[N]; for (int k = 0; k < N; ++k) h[k] = o[k];
            for (int s = 1; s < N; s <<= 1) for (int k = 0; k < N; k += 2 * s) for (int j = k; j < k + s; ++j) { const float a = h[j], b = h[j + s]; h[j] = a + b; h[j + s] = a - b; }
            for (int k = 0; k < N; ++k)
            {
                const auto K = (size_t) k;
                const float inj = (k & 1) ? ir : il;
                line[K][(size_t) lw[K]] = h[k] * 0.25f + inj * 0.5f;
                if (++lw[K] >= (int) line[K].size()) lw[K] = 0;
            }
            float ll = 0, lr = 0;
            for (int k = 0; k < N; ++k) { if (k & 1) lr += o[k] * outSign[k]; else ll += o[k] * outSign[k]; }
            ll *= 0.35f; lr *= 0.35f;
            st[3] += rollA * (ll - st[3]); st[4] += rollA * (lr - st[4]);

            L[i] = erG * (el * 0.9f + vlf) + lateG * st[3];
            R[i] = erG * (er * 0.9f + vlf) + lateG * st[4];
        }
    }

private:
    static constexpr int N = 16;
    struct Allpass
    {
        std::vector<float> b; int w = 0;
        void init (int n) { b.assign ((size_t) std::max (2, n), 0.0f); w = 0; }
        void clear() { std::fill (b.begin(), b.end(), 0.0f); }
        float process (float x, float g)
        {
            const float d = b[(size_t) w]; const float v = x + g * d; b[(size_t) w] = v;
            if (++w >= (int) b.size()) w = 0; return d - g * v;
        }
    };
    struct Tap { int d; float g; int src, out; };

    void buildPatterns()
    {
        // 16 early patterns: (number of taps, spread in ms, decay slope, L/R crossfeed) — small rooms .. large halls
        uint32_t s = 0x9e3779b9u;
        auto rnd = [&] { s = s * 1664525u + 1013904223u; return (float) (s >> 8) / 16777216.0f; };
        for (int p = 0; p < 16; ++p)
        {
            auto& pat = patterns[(size_t) p];
            pat.clear();
            const int nt = 18 + p;                          // denser for bigger spaces
            const float spread = 12.0f + 9.0f * (float) p;  // ms
            const float slope = 3.0f - 0.12f * (float) p;
            for (int k = 0; k < nt; ++k)
            {
                const float t = std::pow (rnd(), 1.4f);
                const float ms = 1.0f + t * spread;
                const float g = (0.9f - 0.6f * t) * std::exp (-slope * t) * (rnd() < 0.5f ? -1.0f : 1.0f);
                const int out = k & 1; const int src = rnd() < 0.72f ? out : 1 - out;
                pat.push_back ({ (int) (ms * 1e-3f * 48000.0f), g * 0.32f, src, out });
            }
        }
    }

    void configure (const Params& P)
    {
        const int key = (int) (P.rt * 100) ^ ((int) P.size << 12) ^ ((int) P.hfm * 37) ^ ((int) P.lfm * 53) ^ ((int) P.hfx << 3)
                        ^ ((int) P.lfx << 7) ^ ((int) P.roll << 2) ^ ((int) P.erRoll << 5) ^ (P.erSel << 20);
        if (key == lastKey) return;
        lastKey = key;
        // late delay lengths scale with Size (25..150 ms average)
        static const float base[N] { 0.53f, 0.61f, 0.67f, 0.71f, 0.79f, 0.83f, 0.89f, 0.97f, 1.03f, 1.09f, 1.13f, 1.21f, 1.27f, 1.31f, 1.39f, 1.43f };
        const float avg = (22.0f + 1.3f * P.size) * 1e-3f * fs;
        for (int k = 0; k < N; ++k)
        {
            const auto K = (size_t) k;
            len[K] = std::min ((int) line[K].size() - 64, std::max (32, (int) (base[k] * avg)));
            const float tot = (float) (len[K] + (int) apLoop[K].b.size());
            auto g = [&] (float rt) { return std::pow (10.0f, -3.0f * tot / (fs * std::max (0.05f, rt))); };
            gMid[K] = g (P.rt); gLo[K] = g (P.rt * P.lfm); gHi[K] = g (P.rt * P.hfm);
            modRate[K] = (0.11f + 0.037f * (float) k) / fs;
            outSign[K] = ((k * 7) % 3 == 0) ? -1.0f : 1.0f;
        }
        lfA = 1.0f - std::exp (-6.2831853f * P.lfx / fs);
        hfA = 1.0f - std::exp (-6.2831853f * P.hfx / fs);
        rollA = 1.0f - std::exp (-6.2831853f * P.roll / fs);
        erLpA = 1.0f - std::exp (-6.2831853f * P.erRoll / fs);
        vlfA = 1.0f - std::exp (-6.2831853f * 80.0f / fs);
        // early pattern scaled by Size
        const float sc = (0.5f + P.size * 0.01f) * fs / 48000.0f;
        taps.clear();
        for (auto t : patterns[(size_t) std::max (0, std::min (15, P.erSel))])
        { t.d = std::max (1, std::min ((int) erBuf[0].size() - 2, (int) ((float) t.d * sc))); taps.push_back (t); }
        static const float vms[4] { 41.0f, 67.0f, 97.0f, 131.0f };
        for (int k = 0; k < 4; ++k) { vlfTap[k] = std::min ((int) vlfBuf.size() - 2, (int) (vms[k] * (0.6f + P.size * 0.01f) * 1e-3f * fs)); vlfGain[k] = 0.35f * std::pow (0.7f, (float) k); }
    }

    float fs = 48000.0f;
    std::vector<std::vector<float>> preD, erBuf;
    std::vector<float> vlfBuf;
    std::array<std::vector<float>, N> line;
    std::array<std::array<Allpass, 4>, 2> apIn;
    std::array<std::array<Allpass, 3>, 2> apEr;
    std::array<Allpass, N> apLoop;
    std::array<int, N> len {}, lw {};
    std::array<float, N> gLo {}, gMid {}, gHi {}, lpS {}, hpS {}, dmp {}, modPh {}, modRate {}, outSign {};
    std::array<std::vector<Tap>, 16> patterns;
    std::vector<Tap> taps;
    int vlfTap[4] {}; float vlfGain[4] {};
    float lfA = 0.05f, hfA = 0.3f, rollA = 0.5f, erLpA = 0.5f, vlfA = 0.01f;
    float st[5] {};
    int wPre = 0, wEr = 0, wVlf = 0, lastKey = -1;
};
} // namespace sm
