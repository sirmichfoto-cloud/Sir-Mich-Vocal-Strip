#pragma once
#include "ModuleBase.h"
#include <juce_dsp/juce_dsp.h>
#include "EqModule.h"     // MatchedBiquad
#include "GalaxyData.h"
#include <cstring>
#include "BinaryData.h"

namespace sm
{
/** Space-echo style tape delay, fitted to the UADx Galaxy Tape Echo.

    input dial -> record stage (tape hysteresis term + soft saturation, sets how hard repeats compress)
    -> tape loop with three playback heads (12 mode switch), motor rate dial or tempo sync,
       wow per tape age (capstan / pinch-roller components scale with the motor speed)
    -> head response (band-pass), intensity feeds the selected heads back into the record stage
       (self-oscillates above ~9 like the original) -> bass / treble -> echo volume
    + spring reverb (measured response) for modes 5-12. */
class TapeEcho : public Module
{
public:
    explicit TapeEcho (juce::AudioProcessorValueTreeState& s) : Module (s, "tapedelay")
    {
        mode = p ("mode"); sync = p ("sync"); rate = p ("rate"); note = p ("tsync"); inten = p ("fb");
        bass = p ("bass"); treb = p ("treble"); in = p ("input"); echo = p ("echo"); rev = p ("rev");
        age = p ("age"); mix = p ("mix");
    }

    void prepare (double sr, int maxBlock, int numCh) override
    {
        Module::prepare (sr, maxBlock, numCh);
        bufLen = (int) std::ceil (12.0 * sr) + 16;
        tape.assign ((size_t) bufLen, 0.0f);
        spring.prepare ({ sr, (juce::uint32) juce::jmax (1, maxBlock), 2 });
        juce::AudioBuffer<float> ir (2, galSpringLen);
        const float* src = reinterpret_cast<const float*> (BinaryData::galaxy_spring_bin);
        for (int c = 0; c < 2; ++c) std::memcpy (ir.getWritePointer (c), src + (size_t) c * galSpringLen, sizeof (float) * (size_t) galSpringLen);
        spring.loadImpulseResponse (std::move (ir), 48000.0, juce::dsp::Convolution::Stereo::yes,
                                    juce::dsp::Convolution::Trim::no, juce::dsp::Convolution::Normalise::no);
        revBuf.setSize (2, juce::jmax (1, maxBlock));
        for (int k = 0; k < 6; ++k) design (headEq[k], galHead[k], 1.0f);
        headMag0 = headMag (1000.0);
        headG = juce::Decibels::decibelsToGain (galHeadGain);
        eqKey = -1e9f; speedKey = -1.0f;
        reset();
    }

    void reset() override
    {
        std::fill (tape.begin(), tape.end(), 0.0f);
        spring.reset();
        for (auto& f : headEq) f.reset();
        for (auto& f : toneEq) f.reset();
        w = 0; wowT = 0.0; wn1 = wn2 = 0.0; dc1 = dcy = 0.0f;
        dSm = -1.0;
    }

    void process (juce::AudioBuffer<float>& buffer) override
    {
        const double fs = sampleRate;
        const int mi = juce::jlimit (0, 11, (int) std::lround (mode->load()));
        const unsigned heads = galModeHeads[mi];
        const bool revOn = galModeRev[mi];

        // motor rate -> head-1 delay
        double d1;
        if (sync->load() > 0.5f)
        {
            static const double beats[8] { 0.25, 1.0 / 3.0, 0.5, 0.75, 1.0, 1.5, 2.0, 4.0 };   // 1/16 1/8T 1/8 1/8D 1/4 1/4D 1/2 1
            d1 = 60.0 / juce::jmax (20.0, hostBpm) * beats[juce::jlimit (0, 7, (int) std::lround (note->load()))];
        }
        else
        {
            const float r = juce::jlimit (0.0f, 10.0f, rate->load()) * 0.5f;
            const int k = juce::jlimit (0, 4, (int) r); const float f = r - (float) k;
            d1 = 1.0e-3 * (galRateMs[k] + (galRateMs[k + 1] - galRateMs[k]) * f);
        }
        d1 = juce::jlimit (0.02, 4.0, d1);
        {   // playback bandwidth follows the tape speed (faster motor = more top end)
            const float spk = (float) juce::jlimit (0.1, 4.0, 0.135 / d1);
            if (std::abs (spk - speedKey) > 0.01f * speedKey)
            {
                speedKey = spk;
                for (int k = 3; k < 6; ++k)
                {
                    GalSec sct = galHead[k];
                    sct.fc *= k == 3 ? std::sqrt (spk) : (spk > 1.0f ? spk : std::pow (spk, 0.6f));
                    design (headEq[k], sct, 1.0f);
                }
                speedNorm = 1.0f / juce::jmax (1.0e-6f, headMag (1000.0) / headMag0);
            }
        }
        if (dSm < 0.0) dSm = d1;
        const double glide = 1.0 - std::exp (-1.0 / (0.25 * fs));       // the motor takes time to change speed

        const float ii = juce::jlimit (0.0f, 10.0f, in->load()) * 0.4f;
        const int ik = juce::jlimit (0, 3, (int) ii); const float ifr = ii - (float) ik;
        float inDb = galInDb[ik] + (galInDb[ik + 1] - galInDb[ik]) * ifr;
        if (in->load() < 2.5f) inDb = galInDb[1] + 30.0f * std::log10 (juce::jmax (0.01f, in->load()) / 2.5f);
        const float gIn = juce::Decibels::decibelsToGain (inDb, -100.0f);

        const float it = juce::jlimit (0.0f, 10.0f, inten->load());
        const int fk = juce::jlimit (0, 9, (int) it); const float ff = it - (float) fk;
        const float gFb = it < 0.05f ? 0.0f : juce::Decibels::decibelsToGain (galFbDb[fk] + (galFbDb[fk + 1] - galFbDb[fk]) * ff, -120.0f);

        auto volDb = [] (float v) { return v < 0.02f ? -120.0f : 30.0f * std::log10 (v / 5.0f); };
        const float gEcho = juce::Decibels::decibelsToGain (galGh + volDb (echo->load()), -120.0f);
        const float gRev = revOn ? juce::Decibels::decibelsToGain (volDb (rev->load()), -120.0f) : 0.0f;

        const float bq = juce::jlimit (-5.0f, 5.0f, bass->load()), tq = juce::jlimit (-5.0f, 5.0f, treb->load());
        if (std::abs (bq - eqKey) + std::abs (tq - eqKeyT) > 0.01f) { setTone (bq, tq); eqKey = bq; eqKeyT = tq; }

        const int ai = juce::jlimit (0, 2, (int) std::lround (age->load()));
        const float wet = juce::jlimit (0.0f, 1.0f, mix->load() * 0.01f);
        const float k = galNL[0], invL = 1.0f / galNL[1], nn = galNL[2], invN = 1.0f / nn;
        const double nLP = 1.0 - std::exp (-2.0 * juce::MathConstants<double>::pi * 1.5 / fs);

        const int n = buffer.getNumSamples(), nch = juce::jmin (2, buffer.getNumChannels());
        float* L = buffer.getWritePointer (0);
        float* R = nch > 1 ? buffer.getWritePointer (1) : L;
        if (revBuf.getNumSamples() < n) revBuf.setSize (2, n, false, false, true);
        float* rl = revBuf.getWritePointer (0); float* rr = revBuf.getWritePointer (1);
        if ((int) echoOut.size() < n) echoOut.resize ((size_t) n);

        for (int i = 0; i < n; ++i)
        {
            const float x = 0.5f * (L[i] + R[i]);
            rl[i] = rr[i] = x * gIn;

            dSm += glide * (d1 - dSm);
            // wow: fractional speed deviation; heard as pitch drift proportional to each head's delay
            const double sp = 0.135 / dSm;                                // motor speed relative to dial 5
            wowT += 1.0 / fs;
            double wv = 0.0;
            for (int q = 0; q < 4; ++q) wv += galWow[ai][q][1] * std::sin (juce::MathConstants<double>::twoPi * galWow[ai][q][0] * sp * wowT + 1.7 * q);
            wn1 += nLP * (rnd() - wn1); wn2 += nLP * (wn1 - wn2);
            wv += (0.0004 + 0.0004 * ai) * wn2 * 25.0;

            // playback heads
            float sum = 0.0f;
            for (int h = 0; h < 3; ++h)
            {
                if ((heads & (1u << h)) == 0) continue;
                const double dd = dSm * galHeadRatio[h] * (1.0 + wv) * fs;
                double rp = (double) w - dd; while (rp < 0.0) rp += bufLen;
                const int i0 = (int) rp; const float fr = (float) (rp - i0);
                const float ym1 = tape[(size_t) ((i0 - 1 + bufLen) % bufLen)], y0 = tape[(size_t) i0],
                            y1 = tape[(size_t) ((i0 + 1) % bufLen)], y2 = tape[(size_t) ((i0 + 2) % bufLen)];
                const float c1 = 0.5f * (y1 - ym1), c2 = ym1 - 2.5f * y0 + 2.0f * y1 - 0.5f * y2, c3 = 0.5f * (y2 - ym1) + 1.5f * (y0 - y1);
                static const float headTrim[3] { 1.0f, 1.175f, 1.318f };   // heads 2/3 +1.4/+2.4 dB vs head 1 (measured, UADx)
                sum += headTrim[h] * (((c3 * fr + c2) * fr + c1) * fr + y0);
            }
            // head response (band-pass), shared by the echo output and the intensity loop
            float hs = sum;
            for (int q = 0; q < 6; ++q) hs = headEq[q].process (hs, 0);
            hs *= headG * speedNorm;

            // record stage: input + intensity feedback, tape hysteresis + saturation
            float u = x * gIn + gFb * hs;
            float v = u + k * u * std::abs (u);
            v = v / std::pow (1.0f + std::pow (std::abs (v) * invL, nn), invN);
            // tiny DC guard in the loop
            const float dcO = v - dc1 + 0.9995f * dcy; dc1 = v; dcy = dcO;
            tape[(size_t) w] = dcO;
            w = (w + 1) % bufLen;

            float e = toneEq[0].process (hs, 0); e = toneEq[1].process (e, 0); e = toneEq[2].process (e, 0);
            echoOut[(size_t) i] = e * gEcho;
        }

        // spring reverb (measured response, Rev Vol 5 reference)
        if (gRev > 0.0f)
        {
            juce::dsp::AudioBlock<float> blk (revBuf.getArrayOfWritePointers(), 2, (size_t) n);
            spring.process (juce::dsp::ProcessContextReplacing<float> (blk));
        }

        for (int i = 0; i < n; ++i)
        {
            const float e = echoOut[(size_t) i];
            const float wl = e + (gRev > 0.0f ? gRev * rl[i] : 0.0f);
            const float wr = e + (gRev > 0.0f ? gRev * rr[i] : 0.0f);
            const float dl = L[i], dr = R[i];
            L[i] = dl + (wl - dl) * wet;
            if (nch > 1) R[i] = dr + (wr - dr) * wet;
        }
        measureOutput (buffer);
    }

private:
    std::atomic<float> *mode, *sync, *rate, *note, *inten, *bass, *treb, *in, *echo, *rev, *age, *mix;
    std::vector<float> tape; int bufLen = 0, w = 0;
    juce::dsp::Convolution spring;
    juce::AudioBuffer<float> revBuf;
    std::vector<float> echoOut;
    MatchedBiquad headEq[6], toneEq[3];
    float headG = 1.0f, eqKey = -1e9f, eqKeyT = -1e9f, speedKey = -1.0f, speedNorm = 1.0f, headMag0 = 1.0f;
    float headMag (double f) const
    {
        const double om = juce::MathConstants<double>::twoPi * f / sampleRate; double m = 1.0;
        for (auto& q : headEq)
        {
            const double c1 = std::cos (om), s1 = std::sin (om), c2 = std::cos (2 * om), s2 = std::sin (2 * om);
            const double nr = q.b0 + q.b1 * c1 + q.b2 * c2, ni = -(q.b1 * s1 + q.b2 * s2);
            const double dr = 1.0 + q.a1 * c1 + q.a2 * c2, di = -(q.a1 * s1 + q.a2 * s2);
            m *= std::sqrt ((nr * nr + ni * ni) / (dr * dr + di * di));
        }
        return (float) m;
    }
    double wowT = 0.0, wn1 = 0.0, wn2 = 0.0, dSm = -1.0;
    float dc1 = 0.0f, dcy = 0.0f;
    unsigned seed = 0x5ace;
    double rnd() { seed = seed * 1664525u + 1013904223u; return (double) ((seed >> 8) & 0xffff) / 32768.0 - 1.0; }

    void design (MatchedBiquad& f, const GalSec& s, float scale)
    {
        const double A = std::pow (10.0, s.g * scale / 40.0), sA = std::sqrt (A), q = s.q;
        double num[3], den[3];
        switch (s.kind)
        {
            case 0: num[0] = 1; num[1] = A / q; num[2] = 1; den[0] = 1; den[1] = 1 / (A * q); den[2] = 1; break;
            case 1: num[0] = A; num[1] = A * sA / q; num[2] = A * A; den[0] = A; den[1] = sA / q; den[2] = 1; break;
            case 2: num[0] = A * A; num[1] = A * sA / q; num[2] = A; den[0] = 1; den[1] = sA / q; den[2] = A; break;
            case 3: num[0] = 1; num[1] = 0; num[2] = 0; den[0] = 1; den[1] = 1 / q; den[2] = 1; break;
            default: num[0] = 0; num[1] = 0; num[2] = 1; den[0] = 1; den[1] = 1 / q; den[2] = 1; break;
        }
        f.design (num, den, juce::jmin ((double) s.fc, 0.45 * sampleRate), sampleRate);
    }

    void setTone (float b, float t)
    {
        design (toneEq[0], b < 0 ? galBassCut[0] : galBassBoost[0], std::abs (b) / 5.0f);
        const GalSec* T = t < 0 ? galTrebCut : galTrebBoost;
        design (toneEq[1], T[0], std::abs (t) / 5.0f);
        design (toneEq[2], T[1], std::abs (t) / 5.0f);
    }
};
} // namespace sm
