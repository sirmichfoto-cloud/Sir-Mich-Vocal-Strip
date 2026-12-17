#include "PluginEditor.h"
#include "BinaryData.h"

//==============================================================================
static float realValue (juce::AudioProcessorParameter* p)
{
    if (auto* r = dynamic_cast<juce::RangedAudioParameter*> (p))
        return r->convertFrom0to1 (r->getValue());
    return p->getValue();
}

static juce::String paramId (juce::AudioProcessorParameter* p)
{
    if (auto* r = dynamic_cast<juce::RangedAudioParameter*> (p))
        return r->getParameterID();
    return {};
}

//==============================================================================
SirMichEditor::SirMichEditor (SirMichProcessor& p)
    : AudioProcessorEditor (&p),
      proc (p),
      params (p.getParameters()),
      dirty (new std::atomic<bool>[(size_t) juce::jmax (1, p.getParameters().size())]),
      web (makeOptions())
{
    seenStateVersion = proc.stateVersion.load();
    for (int i = 0; i < params.size(); ++i)
    {
        dirty[(size_t) i].store (false);
        params[i]->addListener (this);
    }

    addAndMakeVisible (web);
    web.goToURL (juce::WebBrowserComponent::getResourceProviderRoot());

    setResizable (true, true);
    if (auto* c = getConstrainer())
        c->setFixedAspectRatio (16.0 / 9.0);
    setResizeLimits (960, 540, 2880, 1620);
    setSize (1280, 720);

    startTimerHz (30);
}

SirMichEditor::~SirMichEditor()
{
    stopTimer();
    for (auto* prm : params)
        prm->removeListener (this);
}

#if JUCE_MAC || JUCE_WINDOWS
namespace sm { void returnKeyboardFocusToHost (void* nativeHandle); }
#endif

void SirMichEditor::releaseHostFocus()
{
   #if JUCE_MAC || JUCE_WINDOWS
    if (auto* peer = getPeer())
        sm::returnKeyboardFocusToHost (peer->getNativeHandle());
   #endif
}

void SirMichEditor::paint (juce::Graphics& g)   { g.fillAll (juce::Colour (0xff0b0908)); }
void SirMichEditor::resized()                   { web.setBounds (getLocalBounds()); }

//==============================================================================
juce::WebBrowserComponent::Options SirMichEditor::makeOptions()
{
    return juce::WebBrowserComponent::Options {}
       #if JUCE_WINDOWS
        // Edge WebView2 (Chromium); the default backend on Windows is the old IE control, which cannot run this GUI.
        // A DAW's own folder is often not writable, so WebView2 keeps its cache in %TEMP%.
        .withBackend (juce::WebBrowserComponent::Options::Backend::webview2)
        .withWinWebView2Options (juce::WebBrowserComponent::Options::WinWebView2 {}
                                     .withUserDataFolder (juce::File::getSpecialLocation (juce::File::tempDirectory)
                                                              .getChildFile ("SirMichVocalStrip_WebView2")))
       #endif
        .withNativeIntegrationEnabled()
        .withKeepPageLoadedWhenBrowserIsHidden()
        .withResourceProvider ([this] (const juce::String& url) { return getResource (url); })

        .withNativeFunction ("getState", [this] (const Args&, NativeCompletion done)
        {
            done (buildState());
        })
        .withNativeFunction ("setParams", [this] (const Args& a, NativeCompletion done)
        {
            if (a.size() > 0)
                setParamsFromJs (a[0], a.size() > 1 && (bool) a[1]);
            done (juce::var());
        })
        .withNativeFunction ("gesture", [this] (const Args& a, NativeCompletion done)
        {
            if (a.size() > 1)
                gestureFromJs (a[0].toString(), (bool) a[1]);
            done (juce::var());
        })
        .withNativeFunction ("setRack", [this] (const Args& a, NativeCompletion done)
        {
            juce::StringArray types;
            if (a.size() > 0)
                if (auto* arr = a[0].getArray())
                    for (auto& v : *arr)
                        types.add (v.toString());
            proc.setRackOrder (types);
            done (juce::var());
        })
        .withNativeFunction ("releaseFocus", [this] (const Args&, NativeCompletion done)
        {
            juce::MessageManager::callAsync ([sp = juce::Component::SafePointer<SirMichEditor> (this)]
            {
                if (sp != nullptr) sp->releaseHostFocus();
            });
            done (juce::var());
        })
        .withNativeFunction ("setUiState", [this] (const Args& a, NativeCompletion done)
        {
            if (a.size() > 0)
                proc.uiState = a[0].toString();
            done (juce::var());
        })
        .withNativeFunction ("loadUserPresets", [] (const Args&, NativeCompletion done)
        {
            auto f = userPresetFile();
            done (f.existsAsFile() ? juce::var (f.loadFileAsString()) : juce::var ("[]"));
        })
        .withNativeFunction ("saveUserPresets", [] (const Args& a, NativeCompletion done)
        {
            if (a.size() > 0)
            {
                auto f = userPresetFile();
                f.getParentDirectory().createDirectory();
                f.replaceWithText (a[0].toString());
            }
            done (juce::var());
        });
}

std::optional<juce::WebBrowserComponent::Resource> SirMichEditor::getResource (const juce::String& url)
{
    const auto path = url.fromFirstOccurrenceOf ("/", false, false).upToFirstOccurrenceOf ("?", false, false);

    if (path.isEmpty() || path == "index.html")
    {
        const auto* begin = reinterpret_cast<const std::byte*> (BinaryData::index_html);
        std::vector<std::byte> data (begin, begin + BinaryData::index_htmlSize);
        return juce::WebBrowserComponent::Resource { std::move (data), "text/html" };
    }

    if (path.startsWith ("img/") || path.startsWith ("fonts/"))   // GUI images, knob filmstrips, embedded fonts
    {
        const auto file = path.fromLastOccurrenceOf ("/", false, false);
        const auto ext  = file.fromLastOccurrenceOf (".", false, false).toLowerCase();
        const auto mime = ext == "png" ? "image/png" : ext == "jpg" ? "image/jpeg" : ext == "woff2" ? "font/woff2"
                        : ext == "ttf" ? "font/ttf" : "application/octet-stream";
        int size = 0;
        if (const auto* res = BinaryData::getNamedResource (file.replaceCharacters (".-", "__").toRawUTF8(), size))
        {
            const auto* begin = reinterpret_cast<const std::byte*> (res);
            return juce::WebBrowserComponent::Resource { std::vector<std::byte> (begin, begin + size), mime };
        }
    }

    return std::nullopt;
}

//==============================================================================
juce::var SirMichEditor::buildState() const
{
    auto* root = new juce::DynamicObject();

    juce::Array<juce::var> rack;
    for (auto& t : proc.getRackOrder())
        rack.add (t);
    root->setProperty ("rack", rack);

    auto* values = new juce::DynamicObject();
    for (auto* prm : params)
    {
        const auto id = paramId (prm);
        if (id.isNotEmpty())
            values->setProperty (id, realValue (prm));
    }
    root->setProperty ("params", juce::var (values));
    root->setProperty ("ui", proc.uiState);
    root->setProperty ("version", JucePlugin_VersionString);

    return juce::var (root);
}

void SirMichEditor::setParamsFromJs (const juce::var& values, bool withGesture)
{
    auto* obj = values.getDynamicObject();
    if (obj == nullptr)
        return;

    for (auto& prop : obj->getProperties())
    {
        if (auto* prm = proc.apvts.getParameter (prop.name.toString()))
        {
            const float norm = prm->convertTo0to1 ((float) (double) prop.value);
            if (std::abs (norm - prm->getValue()) < 1.0e-7f)
                continue;

            if (withGesture) prm->beginChangeGesture();
            prm->setValueNotifyingHost (norm);
            if (withGesture) prm->endChangeGesture();
        }
    }
}

void SirMichEditor::gestureFromJs (const juce::String& id, bool begin)
{
    if (auto* prm = proc.apvts.getParameter (id))
    {
        if (begin) prm->beginChangeGesture();
        else       prm->endChangeGesture();
    }
}

juce::File SirMichEditor::userPresetFile()
{
    return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
             .getChildFile ("SirMich").getChildFile ("VocalStrip").getChildFile ("user_presets.json");
}

//==============================================================================
void SirMichEditor::parameterValueChanged (int parameterIndex, float)
{
    if (juce::isPositiveAndBelow (parameterIndex, params.size()))
        dirty[(size_t) parameterIndex].store (true);
}

void SirMichEditor::timerCallback()
{
    // 0) the host restored a project/preset after the window opened -> the GUI reloads its whole state
    if (const int sv = proc.stateVersion.load(); sv != seenStateVersion)
    {
        seenStateVersion = sv;
        web.emitEventIfBrowserIsVisible ("reload", juce::var());
    }

    // 1) parameter changes coming from the host (automation, preset recall, undo in DAW)
    auto* changed = new juce::DynamicObject();
    bool any = false;

    for (int i = 0; i < params.size(); ++i)
    {
        if (dirty[(size_t) i].exchange (false))
        {
            const auto id = paramId (params[i]);
            if (id.isNotEmpty())
            {
                changed->setProperty (id, realValue (params[i]));
                any = true;
            }
        }
    }

    const juce::var changedVar (changed);
    if (any)
        web.emitEventIfBrowserIsVisible ("params", changedVar);

    // 2) meters for the modules in the rack
    auto* meters = new juce::DynamicObject();
    for (auto& t : proc.getRackOrder())
    {
        const int idx = proc.moduleIndexForType (t);
        if (idx < 0) continue;

        const auto* m = proc.getModule (idx);
        auto* mv = new juce::DynamicObject();
        mv->setProperty ("vu", m->meterVU.load());
        mv->setProperty ("gr", m->meterGR.load());
        mv->setProperty ("x", m->meterX.load()); mv->setProperty ("y", m->meterY.load());
        mv->setProperty ("il", m->meterInL.load());  mv->setProperty ("ir", m->meterInR.load());
        mv->setProperty ("ol", m->meterOutL.load()); mv->setProperty ("or", m->meterOutR.load());
        meters->setProperty (t, juce::var (mv));
    }
    web.emitEventIfBrowserIsVisible ("meters", juce::var (meters));
}
