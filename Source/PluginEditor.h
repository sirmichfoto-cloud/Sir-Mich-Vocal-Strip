#pragma once
#include <juce_gui_extra/juce_gui_extra.h>
#include "PluginProcessor.h"

/** The editor hosts the HTML/JS rack GUI (Resources/index.html) inside a native WebView.
    JS -> C++ : native functions (getState, setParams, gesture, setRack, setUiState, load/saveUserPresets)
    C++ -> JS : events "params" (host automation / state changes) and "meters" (30 Hz). */
class SirMichEditor : public juce::AudioProcessorEditor,
                      private juce::AudioProcessorParameter::Listener,
                      private juce::Timer
{
public:
    explicit SirMichEditor (SirMichProcessor&);
    ~SirMichEditor() override;

    void paint (juce::Graphics&) override;
    void resized() override;
    void releaseHostFocus();
    int seenStateVersion = 0;

private:
    using NativeCompletion = juce::WebBrowserComponent::NativeFunctionCompletion;
    using Args = juce::Array<juce::var>;

    juce::WebBrowserComponent::Options makeOptions();
    std::optional<juce::WebBrowserComponent::Resource> getResource (const juce::String& url);

    juce::var buildState() const;
    void setParamsFromJs (const juce::var& values, bool withGesture);
    void gestureFromJs (const juce::String& id, bool begin);

    static juce::File userPresetFile();

    // AudioProcessorParameter::Listener (may be called on the audio thread -> only set flags)
    void parameterValueChanged (int parameterIndex, float newValue) override;
    void parameterGestureChanged (int, bool) override {}

    void timerCallback() override;

    SirMichProcessor& proc;
    juce::Array<juce::AudioProcessorParameter*> params;
    std::unique_ptr<std::atomic<bool>[]> dirty;

    juce::WebBrowserComponent web;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SirMichEditor)
};
