#pragma once
#include "AlterBoy.h"

namespace sm
{
/** TALENT: Auto-Tune Realtime Advanced style pitch correction, built from the Antares/UA manual
    (the UAD plug-ins need UAD DSP hardware, so they could not be measured here).

    Same PSOLA engine as the Formant module (formants preserved). Correction per the manual:
      - the input pitch is compared with the scale (Key + Scale, reference A = 440 Hz + Detune);
        the nearest scale note is the target, and the input is moved towards it.
      - Retune Speed (0..400 ms): how fast the correction is applied; 0 = instant (the "Auto-Tune effect",
        vibrato removed), larger values let vibrato and gestures through.
      - Flex-Tune (0..100): shrinks the correction zone around each note; outside it the pitch passes untouched.
      - Humanize (0..100): slower Retune Speed for the sustained part of long notes.
      - Natural Vibrato (-12..+12 dB): scales the vibrato already in the voice (also when the note is not corrected).
      - Targeting Ignores Vibrato: wide vibrato stays on one target note.
      - Input Type: detector range (Soprano / Alto-Tenor / Low Male / Instrument).
    Interpretations (the manual gives no numbers): Retune Speed is the ~95 % time of a first-order glide
    (time constant = speed / 3); Flex-Tune zone = 50 cents x (1 - flex/100)^1.5 with a 15-cent fade;
    Humanize slows the sustained part (after 120 ms) to speed x(1 + 3h) + 150 ms x h; vibrato = pitch above 3 Hz. */
class Talent : public AlterBoy
{
public:
    explicit Talent (juce::AudioProcessorValueTreeState& s) : AlterBoy (s, "autotune")
    {
        key = p ("key"); scale = p ("scale"); speed = p ("speed"); humanize = p ("humanize"); flex = p ("flex");
        natvib = p ("natvib"); detune = p ("detune"); input = p ("input"); ignvib = p ("ignvib");
    }

    void prepare (double sr, int maxBlock, int numCh) override
    {
        AlterBoy::prepare (sr, maxBlock, numCh);
        hopT = 256.0 / sr;
    }

    void reset() override
    {
        AlterBoy::reset();
        held = -1; corr = 0.0; noteT = 0.0; slow = -1.0; meterX.store (-1.0f); meterY.store (0.0f);
    }

    void process (juce::AudioBuffer<float>& b) override
    {
        static const double rng[4][2] { { 150.0, 1100.0 }, { 75.0, 800.0 }, { 50.0, 400.0 }, { 45.0, 1100.0 } };
        const int it = juce::jlimit (0, 3, (int) std::lround (input->load()));
        fMin = rng[it][0]; fMax = rng[it][1];
        AlterBoy::process (b);
    }

protected:
    double tuneMidi (double mIn) override
    {
        static const int sc[8][12] {
            { 0, 2, 4, 5, 7, 9, 11, -1 }, { 0, 2, 3, 5, 7, 8, 10, -1 }, { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 },
            { 0, 2, 3, 5, 7, 8, 11, -1 }, { 0, 2, 4, 7, 9, -1 }, { 0, 3, 5, 7, 10, -1 }, { 0, 3, 5, 6, 7, 10, -1 }, { 0, 2, 3, 5, 7, 9, 10, -1 } };
        const int k = juce::jlimit (0, 11, (int) std::lround (key->load()));
        const int s = juce::jlimit (0, 7, (int) std::lround (scale->load()));
        const double ref = detune->load() / 100.0;                     // cents -> semitones, shifts the grid
        const double m = mIn - ref;

        // vibrato component (pitch above ~3 Hz) and Natural Vibrato
        if (slow < 0.0) slow = m;
        const double aS = 1.0 - std::exp (-hopT * 2.0 * juce::MathConstants<double>::pi * 3.0);
        slow += aS * (m - slow);
        const double vib = m - slow;
        const double gv = std::pow (10.0, juce::jlimit (-12.0f, 12.0f, natvib->load()) / 20.0);
        const double mv = m + (gv - 1.0) * vib;                         // input with scaled vibrato

        // nearest scale note (with a little hysteresis; Ignore Vibrato judges the slow pitch only)
        const double judge = ignvib->load() > 0.5f ? slow : mv;
        auto allowed = [&] (int n) { const int pc = ((n - k) % 12 + 12) % 12; for (int q = 0; q < 12 && sc[s][q] >= 0; ++q) if (sc[s][q] == pc) return true; return false; };
        int best = -1; double bd = 1e9;
        for (int n = (int) std::floor (judge) - 7; n <= (int) std::ceil (judge) + 7; ++n)
            if (allowed (n) && std::abs (n - judge) < bd) { bd = std::abs (n - judge); best = n; }
        if (best < 0) return mIn;
        if (held >= 0 && held != best && allowed (held) && std::abs (judge - held) < std::abs (judge - best) + 0.08) best = held;
        if (best != held) { held = best; noteT = 0.0; } else noteT += hopT;

        // Flex-Tune: correction only inside the zone around the note
        const double fl = juce::jlimit (0.0f, 100.0f, flex->load()) / 100.0;
        const double zone = 0.5 * std::pow (1.0 - fl, 1.5) + 0.02;
        const double dev = std::abs (mv - best);
        const double w = fl <= 0.0 ? 1.0 : juce::jlimit (0.0, 1.0, (zone + 0.15 - dev) / 0.15);
        const double want = w * (best - mv);

        // Retune Speed (+ Humanize on the sustained part)
        double sp = juce::jlimit (0.0f, 400.0f, speed->load()) * 1.0e-3;
        const double h = juce::jlimit (0.0f, 100.0f, humanize->load()) / 100.0;
        if (h > 0.0 && noteT > 0.12) { const double r = juce::jmin (1.0, (noteT - 0.12) / 0.25); sp = sp * (1.0 + 3.0 * h * r) + 0.15 * h * r; }
        const double tau = sp / 3.0;
        corr = tau < 1.0e-4 ? want : corr + (1.0 - std::exp (-hopT / tau)) * (want - corr);

        meterX.store ((float) (best + ref)); meterY.store ((float) (corr * 100.0));
        return mv + corr + ref;
    }

    void tuneUnvoiced() override { held = -1; slow = -1.0; meterX.store (-1.0f); meterY.store (0.0f); }

private:
    std::atomic<float> *key {}, *scale {}, *speed {}, *humanize {}, *flex {}, *natvib {}, *detune {}, *input {}, *ignvib {};
    int held = -1; double corr = 0.0, noteT = 0.0, slow = -1.0, hopT = 256.0 / 48000.0;
};
} // namespace sm
