#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_dsp/juce_dsp.h>
#include "ParamDefs.h"
#include "Modules/ModuleBase.h"

class SirMichProcessor : public juce::AudioProcessor, private juce::AsyncUpdater
{
public:
    SirMichProcessor();
    ~SirMichProcessor() override = default;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    void processBlockBypassed (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    juce::AudioProcessorParameter* getBypassParameter() const override { return bypassParam; }

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return JucePlugin_Name; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 3.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    //==============================================================================
    juce::AudioProcessorValueTreeState apvts;

    /** Rack order (module type ids). Message thread only. */
    void setRackOrder (const juce::StringArray& types);
    juce::StringArray getRackOrder() const { const juce::ScopedLock sl (rackLock); return rackTypes; }

    /** Incremented whenever the host restores a state; the editor reloads the GUI when it changes. */
    std::atomic<int> stateVersion { 0 };

    /** GUI-side state (A/B slots, preset names) persisted in the project. Message thread only. */
    juce::String uiState;

    int moduleIndexForType (const juce::String& type) const;
    const sm::Module* getModule (int index) const { return modules[(size_t) index].get(); }
    bool isModuleOn (int index) const { return onParams[(size_t) index]->load() > 0.5f; }

    static constexpr int kMaxModules = 32;
    static constexpr int kMaxAll = 64;   // all module objects (every copy of every type)

private:
    static juce::AudioProcessorValueTreeState::ParameterLayout createLayout();

    std::vector<std::unique_ptr<sm::Module>> modules;   // index = position in sm::kModules
    std::vector<std::atomic<float>*> onParams;

    struct Order { int count = 0; int idx[kMaxModules] {}; };
    Order orders[2];
    std::atomic<int> activeOrder { 0 };
    juce::StringArray rackTypes;
    juce::CriticalSection rackLock;
    int preparedBlock = 0;   // largest block the modules were prepared for (hosts like FL Studio may send bigger ones)
    void processChunk (juce::AudioBuffer<float>& buffer);
    int chunkOffset = 0; double freePpq = 0.0;

    // Constant plug-in latency: sum of all modules' latencies. Whatever is not processed in a block
    // (bypassed / not in the rack) is made up by this delay so the output timing never changes.
    int totalLatency = 0, maxLatency = 0;
    std::atomic<int> pendingLatency { 0 };
    void handleAsyncUpdate() override { setLatencySamples (pendingLatency.load()); }
    juce::AudioBuffer<float> compBuf;
    int compWrite = 0;
    void compensate (juce::AudioBuffer<float>& buffer, int delaySamples);

    // Global bypass (also the host's bypass): output = input delayed by the plug-in latency, 20 ms crossfade.
    juce::AudioParameterBool* bypassParam = nullptr;
    juce::AudioBuffer<float> dryBuf, dryDelay;
    int dryWrite = 0;
    float bypMix = 0.0f, bypStep = 0.001f;
    void delayDry (int numCh, int n);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SirMichProcessor)
};
