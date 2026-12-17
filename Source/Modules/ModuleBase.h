#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include <atomic>
#include <cmath>

namespace sm
{
/** Base class for every rack module.
    A module reads its parameters straight from the APVTS (lock-free atomics),
    processes the buffer in place and publishes meter values for the GUI. */
/** Copy suffix ("", "x2", "x3") appended to the type of modules constructed on this thread: lets the processor
    build several copies of one module class, each reading its own parameters ("<type>x2_<id>"). */
inline juce::String& moduleCopySuffix() { static thread_local juce::String s; return s; }

class Module
{
public:
    void setHostBpm (double b) noexcept { hostBpm = b; }
    /** Song position (quarter notes) at the start of the block, for grid-locked effects; playing = transport runs. */
    void setHostPosition (double ppq, bool playing) noexcept { hostPpq = ppq; hostPlaying = playing; }
    Module (juce::AudioProcessorValueTreeState& s, const juce::String& typeId) : type (typeId + moduleCopySuffix()), apvts (s) {}
    virtual ~Module() = default;

    virtual void prepare (double sr, int maxBlock, int numChannels)
    {
        sampleRate = sr; blockSize = maxBlock; channels = numChannels;
    }
    virtual void reset() {}
    virtual void process (juce::AudioBuffer<float>& buffer) = 0;
    virtual int getLatencySamples() const { return 0; }
    /** Upper bound of getLatencySamples() (buffers are sized for it in prepareToPlay). */
    virtual int getMaxLatencySamples() const { return getLatencySamples(); }
    /** Called by the processor at the start of every block, before the latency is summed: modules with a
        variable (tempo-dependent) latency latch their new value here. */
    virtual void updateLatency (double /*bpm*/, bool /*playing*/) {}
    /** Variable-latency modules only count while they are in the rack. */
    virtual bool hasVariableLatency() const { return false; }

    /** Meter values the GUI reads: output level in VU dB (0 VU = -18 dBFS) and gain reduction in dB (<= 0). */
    std::atomic<float> meterVU { -60.0f }, meterGR { 0.0f };
    /** Free meter pair for special displays (TALENT: x = target MIDI note or -1, y = correction in cents). */
    std::atomic<float> meterX { -1.0f }, meterY { 0.0f };
    /** Per-channel VU (dB, 0 VU = -18 dBFS) at the module's input and output, for the two-meter modules. */
    std::atomic<float> meterInL { -60.0f }, meterInR { -60.0f }, meterOutL { -60.0f }, meterOutR { -60.0f };

    void measureInput (const juce::AudioBuffer<float>& b)
    {
        float l, r; chanVU (b, l, r); meterInL.store (l); meterInR.store (r);
    }

    const juce::String type;

protected:
    juce::AudioProcessorValueTreeState& apvts;
    double sampleRate = 44100.0;
    double hostBpm = 120.0;                 // set by the processor each block (tempo-synced modules)
    double hostPpq = 0.0; bool hostPlaying = false;
    int blockSize = 512, channels = 2;

    /** Raw (de-normalised) value pointer for one of this module's parameters, e.g. p("gain") -> "<type>_gain". */
    std::atomic<float>* p (const char* id) const
    {
        auto* v = apvts.getRawParameterValue (type + "_" + id);
        jassert (v != nullptr);
        return v;
    }

    void measureOutput (const juce::AudioBuffer<float>& b)
    {
        float sum = 0.0f;
        const int n = b.getNumSamples();
        for (int ch = 0; ch < b.getNumChannels(); ++ch)
        {
            auto* d = b.getReadPointer (ch);
            for (int i = 0; i < n; ++i) sum += d[i] * d[i];
        }
        const float rms = std::sqrt (sum / (float) juce::jmax (1, n * b.getNumChannels()));
        meterVU.store (juce::Decibels::gainToDecibels (rms, -100.0f) + 18.0f);
        float l, r; chanVU (b, l, r); meterOutL.store (l); meterOutR.store (r);
    }

    static void chanVU (const juce::AudioBuffer<float>& b, float& l, float& r)
    {
        const int n = juce::jmax (1, b.getNumSamples()), nch = b.getNumChannels();
        auto rmsOf = [&] (int ch) {
            float s = 0.0f; auto* d = b.getReadPointer (ch);
            for (int i = 0; i < b.getNumSamples(); ++i) s += d[i] * d[i];
            return juce::Decibels::gainToDecibels (std::sqrt (s / (float) n), -100.0f) + 18.0f; };
        l = nch > 0 ? rmsOf (0) : -82.0f;
        r = nch > 1 ? rmsOf (1) : l;
    }
};

/** Placeholder until the module's real DSP model is implemented: audio passes untouched, meters work. */
class PassThroughModule : public Module
{
public:
    using Module::Module;
    void process (juce::AudioBuffer<float>& buffer) override
    {
        measureOutput (buffer);
        meterGR.store (0.0f);
    }
};
} // namespace sm
