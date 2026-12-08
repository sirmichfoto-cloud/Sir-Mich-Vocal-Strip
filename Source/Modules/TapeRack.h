#pragma once
#include "TapeEcho.h"
#include "HDelay.h"

namespace sm
{
/** Tape Delay module with two tabs: Space Echo (TapeEcho) and H-Delay (HDelay). */
class TapeRack : public Module
{
public:
    explicit TapeRack (juce::AudioProcessorValueTreeState& s) : Module (s, "tapedelay"), te (s), hd (s) { eng = p ("eng"); }
    void prepare (double sr, int maxBlock, int numCh) override { Module::prepare (sr, maxBlock, numCh); te.prepare (sr, maxBlock, numCh); hd.prepare (sr, maxBlock, numCh); }
    void reset() override { te.reset(); hd.reset(); }
    void process (juce::AudioBuffer<float>& b) override
    {
        const int e = eng->load() > 0.5f ? 1 : 0;
        if (e != last) { if (e) hd.reset(); else te.reset(); last = e; }
        te.setHostBpm (hostBpm); hd.setHostBpm (hostBpm);
        if (e) hd.process (b); else te.process (b);
    }
private:
    TapeEcho te; HDelay hd; std::atomic<float>* eng {}; int last = -1;
};
} // namespace sm
