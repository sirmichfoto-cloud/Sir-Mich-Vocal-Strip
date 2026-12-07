# Sir Mich Vocal Strip

Rack-style vocal channel strip (VST3 / AU / Standalone), JUCE 8.

## Build
```
bash build.sh
```
Finds your JUCE (8.x) or downloads it, builds Release, installs VST3 + AU into
`~/Library/Audio/Plug-Ins`, writes everything to `build.log`.

## Layout
- `Resources/index.html` — the whole GUI (HTML/CSS/JS), shown in a native WebView. Also opens in any browser as a prototype.
- `params.json` — parameter table dumped from the GUI; `gen_params.py` turns it into `Source/ParamDefs.h`.
- `Source/PluginProcessor.*` — parameters (APVTS), rack order, module chain, state.
- `Source/PluginEditor.*` — WebView host + JS bridge (native functions, `params` / `meters` events).
- `Source/Modules/` — one DSP class per module (currently pass-through placeholders).

Parameter IDs are `<module>_<param>` (e.g. `fet_in`, `eq_shpf`) and must never change once used in projects.
