#include "PluginProcessor.h"
#include <cstdlib>
#include "PluginEditor.h"
#include "Modules/Neve1073.h"
#include "Modules/Fet1176.h"
#include "Modules/EqModule.h"
#include "Modules/OptoComp.h"
#include "Modules/TapeMachine.h"
#include "Modules/Lex224.h"
#include "Modules/TapeRack.h"
#include "Modules/Chorus.h"
#include "Modules/Doubler.h"
#include "Modules/DeEsser.h"
#include "Modules/Saturator.h"
#include "Modules/AlterBoy.h"
#include "Modules/H910.h"
#include "Modules/Talent.h"
#include "Modules/GhostFx.h"

using namespace sm;

//==============================================================================
juce::AudioProcessorValueTreeState::ParameterLayout SirMichProcessor::createLayout()
{
    juce::AudioProcessorValueTreeState::ParameterLayout layout;
    layout.add (std::make_unique<juce::AudioParameterBool> (juce::ParameterID { "global_bypass", 1 }, "Bypass", false));

    for (const auto& d : kParams)
    {
        const juce::ParameterID pid { d.id, 1 };
        const juce::String name (d.name);

        switch (d.type)
        {
            case PType::Bool:
                layout.add (std::make_unique<juce::AudioParameterBool> (pid, name, d.def > 0.5f));
                break;

            case PType::Choice:
                layout.add (std::make_unique<juce::AudioParameterChoice> (
                    pid, name, juce::StringArray::fromTokens (d.choices, "|", ""), (int) d.def));
                break;

            case PType::Float:
            {
                juce::NormalisableRange<float> range (d.min, d.max);

                if (d.log)
                {
                    range = juce::NormalisableRange<float> (
                        d.min, d.max,
                        [] (float start, float end, float n)  { return start * std::pow (end / start, n); },
                        [] (float start, float end, float v)  { return std::log (v / start) / std::log (end / start); });
                }

                layout.add (std::make_unique<juce::AudioParameterFloat> (
                    pid, name, range, d.def,
                    juce::AudioParameterFloatAttributes().withStringFromValueFunction (
                        [] (float v, int) { return juce::String (v, std::abs (v) < 10.0f ? 2 : 1); })));
                break;
            }
        }
    }

    return layout;
}

//==============================================================================
SirMichProcessor::SirMichProcessor()
    : AudioProcessor (BusesProperties()
                          .withInput  ("Input",  juce::AudioChannelSet::stereo(), true)
                          .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "SirMichVocalStrip", createLayout())
{
    bypassParam = dynamic_cast<juce::AudioParameterBool*> (apvts.getParameter ("global_bypass"));
    for (const auto& m : kModules)
    {
        // Real DSP models replace PassThroughModule one by one.
        const juce::String t (m.base), key (m.type);
        moduleCopySuffix() = key.substring (t.length());   // "" for the first copy, "x2"/"x3" for the others
        if (t == "ghost") modules.push_back (std::make_unique<GhostFx> (apvts));
        else if (t == "preamp") modules.push_back (std::make_unique<Neve1073> (apvts));
        else if (t == "fet") modules.push_back (std::make_unique<Fet1176> (apvts));
        else if (t == "eq")  modules.push_back (std::make_unique<EqModule> (apvts));
        else if (t == "la2a") modules.push_back (std::make_unique<OptoComp> (apvts, OptoComp::Kind::LA2A));
        else if (t == "la3a") modules.push_back (std::make_unique<OptoComp> (apvts, OptoComp::Kind::LA3A));
        else if (t == "tapesat") modules.push_back (std::make_unique<TapeMachine> (apvts));
        else if (t == "reverb") modules.push_back (std::make_unique<Lex224> (apvts));
        else if (t == "tapedelay") modules.push_back (std::make_unique<TapeRack> (apvts));
        else if (t == "chorus") modules.push_back (std::make_unique<Chorus> (apvts));
        else if (t == "doubler") modules.push_back (std::make_unique<Doubler> (apvts));
        else if (t == "deesser") modules.push_back (std::make_unique<DeEsser> (apvts));
        else if (t == "saturator") modules.push_back (std::make_unique<Saturator> (apvts));
        else if (t == "formant") modules.push_back (std::make_unique<AlterBoy> (apvts));
        else if (t == "h9") modules.push_back (std::make_unique<H910> (apvts));
        else if (t == "autotune") modules.push_back (std::make_unique<Talent> (apvts));
        else               modules.push_back (std::make_unique<PassThroughModule> (apvts, m.base));
        moduleCopySuffix() = {};
        onParams.push_back (apvts.getRawParameterValue (juce::String (m.type) + "_on"));
    }

    // Default rack for a fresh instance (matches the GUI's first factory preset "Default").
    setRackOrder ({ "preamp", "fet", "eq" });

    // Measurement hook: SM_RACK="la2a,eq" (environment) overrides the default rack of a fresh instance.
    if (const char* env = std::getenv ("SM_RACK"))
        setRackOrder (juce::StringArray::fromTokens (juce::String (env), ",", ""));
}

int SirMichProcessor::moduleIndexForType (const juce::String& type) const
{
    for (int i = 0; i < kNumModules; ++i)
        if (type == kModules[i].type)
            return i;
    return -1;
}

void SirMichProcessor::setRackOrder (const juce::StringArray& types)
{
    const juce::ScopedLock sl (rackLock);
    rackTypes.clear();
    const int next = 1 - activeOrder.load();
    auto& o = orders[next];
    o.count = 0;

    for (auto& t : types)
    {
        const int idx = moduleIndexForType (t);
        if (idx >= 0 && o.count < kMaxModules && ! rackTypes.contains (t))
        {
            o.idx[o.count++] = idx;
            rackTypes.add (t);
        }
    }

    activeOrder.store (next);
}

//==============================================================================
bool SirMichProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto out = layouts.getMainOutputChannelSet();
    if (out != juce::AudioChannelSet::stereo() && out != juce::AudioChannelSet::mono())
        return false;
    return layouts.getMainInputChannelSet() == out;
}

void SirMichProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    const int ch = juce::jmax (1, getTotalNumOutputChannels());
    // the latency reported here must equal what processBlock will report, otherwise hosts that re-prepare on a
    // latency change (Cubase, FL Studio...) end up in an endless prepare -> latency change -> prepare loop
    totalLatency = 0; maxLatency = 0;
    bool inRack[kMaxAll] {};
    {
        const Order& o = orders[activeOrder.load()];
        for (int i = 0; i < o.count; ++i) if (o.idx[i] < kMaxAll) inRack[o.idx[i]] = true;
    }
    for (size_t i = 0; i < modules.size(); ++i)
    {
        auto& m = modules[i];
        m->prepare (sampleRate, samplesPerBlock, ch);
        m->reset();
        if (! m->hasVariableLatency() || (i < (size_t) kMaxAll && inRack[i])) totalLatency += m->getLatencySamples();
        maxLatency += m->getMaxLatencySamples();
    }
    compBuf.setSize (juce::jmax (2, ch), maxLatency + samplesPerBlock + 1);
    compBuf.clear();
    compWrite = 0;
    dryBuf.setSize (juce::jmax (2, ch), samplesPerBlock);
    dryDelay.setSize (juce::jmax (2, ch), maxLatency + samplesPerBlock + 1);
    dryDelay.clear(); dryWrite = 0;
    bypStep = (float) (1.0 / (0.020 * sampleRate));
    bypMix = bypassParam != nullptr && bypassParam->get() ? 1.0f : 0.0f;
    preparedBlock = juce::jmax (1, samplesPerBlock);
    pendingLatency = totalLatency;
    setLatencySamples (totalLatency);
}

void SirMichProcessor::compensate (juce::AudioBuffer<float>& buffer, int delaySamples)
{
    const int size = compBuf.getNumSamples();
    const int n = buffer.getNumSamples();
    const int nch = juce::jmin (buffer.getNumChannels(), compBuf.getNumChannels());
    if (size <= 1) return;
    delaySamples = juce::jlimit (0, size - 1, delaySamples);

    for (int c = 0; c < nch; ++c)
    {
        auto* x = buffer.getWritePointer (c);
        auto* d = compBuf.getWritePointer (c);
        int w = compWrite;
        for (int i = 0; i < n; ++i)
        {
            d[w] = x[i];
            int r = w - delaySamples; if (r < 0) r += size;
            x[i] = d[r];
            if (++w == size) w = 0;
        }
    }
    compWrite = (compWrite + n) % size;
}

/** Copies the (input) block into dryBuf and replaces it with the same audio delayed by the plug-in latency. */
void SirMichProcessor::delayDry (int numCh, int n)
{
    const int size = dryDelay.getNumSamples();
    for (int c = 0; c < numCh; ++c)
    {
        auto* x = dryBuf.getWritePointer (c);
        auto* d = dryDelay.getWritePointer (c);
        int w = dryWrite;
        for (int i = 0; i < n; ++i)
        {
            d[w] = x[i];
            int r = w - totalLatency; if (r < 0) r += size;
            x[i] = d[r];
            if (++w == size) w = 0;
        }
    }
    dryWrite = (dryWrite + n) % juce::jmax (1, size);
}

void SirMichProcessor::processBlockBypassed (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    // host bypass without our bypass parameter: keep the timing (delay = reported latency)
    const int n = buffer.getNumSamples(), nch = juce::jmin (buffer.getNumChannels(), dryBuf.getNumChannels());
    if (n > dryBuf.getNumSamples()) dryBuf.setSize (dryBuf.getNumChannels(), n, false, false, true);
    for (int c = 0; c < nch; ++c) dryBuf.copyFrom (c, 0, buffer, c, 0, n);
    delayDry (nch, n);
    for (int c = 0; c < nch; ++c) buffer.copyFrom (c, 0, dryBuf, c, 0, n);
}

void SirMichProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;

    for (int ch = getTotalNumInputChannels(); ch < getTotalNumOutputChannels(); ++ch)
        buffer.clear (ch, 0, buffer.getNumSamples());

    if (preparedBlock <= 0)   // processBlock before prepareToPlay (seen while some hosts load a project): pass audio through
        return;

    // Some hosts (FL Studio in particular) send blocks larger than the size given to prepareToPlay.
    // The modules (oversamplers, FFT buffers...) are sized for preparedBlock, so process in chunks.
    const int total = buffer.getNumSamples(), nch = buffer.getNumChannels();
    chunkOffset = 0;
    if (total <= preparedBlock) { processChunk (buffer); return; }
    for (int start = 0; start < total; start += preparedBlock)
    {
        const int len = juce::jmin (preparedBlock, total - start);
        float* ptrs[8] {};
        for (int c = 0; c < juce::jmin (nch, 8); ++c) ptrs[c] = buffer.getWritePointer (c) + start;
        juce::AudioBuffer<float> sub (ptrs, juce::jmin (nch, 8), len);
        chunkOffset = start;
        processChunk (sub);
    }
}

void SirMichProcessor::processChunk (juce::AudioBuffer<float>& buffer)
{

    const int nBlk = buffer.getNumSamples(), nchB = juce::jmin (buffer.getNumChannels(), dryBuf.getNumChannels());
    if (nBlk > dryBuf.getNumSamples()) dryBuf.setSize (dryBuf.getNumChannels(), nBlk, false, false, true);
    for (int c = 0; c < nchB; ++c) dryBuf.copyFrom (c, 0, buffer, c, 0, nBlk);

    const Order order = orders[activeOrder.load()];   // local copy: GUI may swap orders at any time

    double bpm = 120.0, ppq = 0.0; bool playing = false, hasPpq = false;
    if (auto* ph = getPlayHead())
        if (auto pos = ph->getPosition())
        {
            if (auto b = pos->getBpm()) bpm = *b;
            playing = pos->getIsPlaying();
            if (auto q = pos->getPpqPosition()) { ppq = *q; hasPpq = true; }
        }
    // chunked blocks: advance the song position by the chunk offset; free-running clock when the host gives none
    if (hasPpq && playing) { ppq += chunkOffset * bpm / (60.0 * getSampleRate()); freePpq = ppq + buffer.getNumSamples() * bpm / (60.0 * getSampleRate()); }
    else { ppq = freePpq; freePpq += buffer.getNumSamples() * bpm / (60.0 * juce::jmax (1.0, getSampleRate())); }

    // variable latency (Ghost FX "Follow Signal" look-ahead): re-sum and tell the host when it changes
    {
        bool inRack[kMaxAll] {};
        for (int i = 0; i < order.count; ++i) if (order.idx[i] < kMaxAll) inRack[order.idx[i]] = true;
        int lat = 0;
        for (size_t i = 0; i < modules.size(); ++i)
        {
            auto& m = modules[i];
            m->updateLatency (bpm, playing);
            if (m->hasVariableLatency() && ! (i < (size_t) kMaxAll && inRack[i])) continue;
            lat += m->getLatencySamples();
        }
        lat = juce::jlimit (0, maxLatency, lat);
        if (lat != totalLatency)
        {
            totalLatency = lat;
            compBuf.clear(); dryDelay.clear();
            pendingLatency = lat;
            triggerAsyncUpdate();
        }
    }

    int processedLatency = 0;
    for (int i = 0; i < order.count; ++i)
    {
        const int idx = order.idx[i];
        if (onParams[(size_t) idx]->load() > 0.5f)
        {
            modules[(size_t) idx]->setHostBpm (bpm);
            modules[(size_t) idx]->setHostPosition (ppq, playing);
            modules[(size_t) idx]->measureInput (buffer);
            modules[(size_t) idx]->process (buffer);
            processedLatency += modules[(size_t) idx]->getLatencySamples();
        }
    }

    if (totalLatency > 0)
        compensate (buffer, totalLatency - processedLatency);

    // global bypass: crossfade to the latency-aligned dry signal (the rack keeps running, so no jumps)
    delayDry (nchB, nBlk);
    const float target = bypassParam != nullptr && bypassParam->get() ? 1.0f : 0.0f;
    if (target > 0.0f || bypMix > 0.0f)
    {
        for (int i = 0; i < nBlk; ++i)
        {
            bypMix = target > bypMix ? juce::jmin (target, bypMix + bypStep) : juce::jmax (target, bypMix - bypStep);
            for (int c = 0; c < nchB; ++c)
            {
                auto* y = buffer.getWritePointer (c);
                y[i] += bypMix * (dryBuf.getSample (c, i) - y[i]);
            }
        }
    }
}

//==============================================================================
void SirMichProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    auto state = apvts.copyState();
    state.setProperty ("rack", rackTypes.joinIntoString (","), nullptr);
    state.setProperty ("ui", uiState, nullptr);
    state.setProperty ("version", JucePlugin_VersionString, nullptr);

    if (auto xml = state.createXml())
        copyXmlToBinary (*xml, destData);
}

void SirMichProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    if (auto xml = getXmlFromBinary (data, sizeInBytes))
    {
        auto state = juce::ValueTree::fromXml (*xml);
        if (! state.hasType (apvts.state.getType()))
            return;

        const auto rack = state.getProperty ("rack").toString();
        uiState = state.getProperty ("ui").toString();
        apvts.replaceState (state);
        setRackOrder (juce::StringArray::fromTokens (rack, ",", ""));
        ++stateVersion;
    }
}

//==============================================================================
juce::AudioProcessorEditor* SirMichProcessor::createEditor()
{
    return new SirMichEditor (*this);
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new SirMichProcessor();
}
