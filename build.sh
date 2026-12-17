#!/bin/bash
# Sir Mich Vocal Chain — build + install (macOS)
# Usage:  bash build.sh
# Everything is logged to build.log next to this script.

cd "$(dirname "$0")" || exit 1
LOG="$PWD/build.log"
exec > >(tee "$LOG") 2>&1

echo "=== Sir Mich Vocal Chain build — $(date) ==="
sw_vers 2>/dev/null; echo "arch: $(uname -m)"
echo "--- tools"
# cmake may live outside PATH (CMake.app, Homebrew) -> look around, else fetch a portable copy into .tools/
if ! command -v cmake >/dev/null; then
  for c in /opt/homebrew/bin/cmake /usr/local/bin/cmake /Applications/CMake.app/Contents/bin/cmake \
           "$HOME/Applications/CMake.app/Contents/bin/cmake" "$PWD/.tools/cmake/CMake.app/Contents/bin/cmake"; do
    if [ -x "$c" ]; then export PATH="$(dirname "$c"):$PATH"; break; fi
  done
fi
if ! command -v cmake >/dev/null; then
  C=$(mdfind "kMDItemFSName == 'cmake'" 2>/dev/null | grep -E "/bin/cmake$" | head -1)
  [ -n "$C" ] && [ -x "$C" ] && export PATH="$(dirname "$C"):$PATH"
fi
if ! command -v cmake >/dev/null; then
  echo "cmake not found -> downloading portable CMake 3.31.6 into .tools/"
  mkdir -p .tools && curl -L --fail -o .tools/cmake.tgz \
    https://github.com/Kitware/CMake/releases/download/v3.31.6/cmake-3.31.6-macos-universal.tar.gz \
    && tar -xzf .tools/cmake.tgz -C .tools && mv .tools/cmake-3.31.6-macos-universal .tools/cmake && rm .tools/cmake.tgz
  export PATH="$PWD/.tools/cmake/CMake.app/Contents/bin:$PATH"
fi
command -v cmake >/dev/null && { echo "cmake: $(command -v cmake)"; cmake --version | head -1; } || { echo "### cmake NOT FOUND"; exit 1; }
xcode-select -p 2>/dev/null || echo "xcode-select: no developer tools"
clang --version 2>/dev/null | head -1

# --- locate JUCE (8.x required for the WebView GUI) ----------------------------
find_juce() {
  for d in "$JUCE_DIR" "$HOME/JUCE" "$HOME/Documents/JUCE" "$HOME/Desktop/JUCE" "$HOME/Developer/JUCE" \
           "$HOME/Applications/JUCE" "/Applications/JUCE" "$HOME/Desktop/CLAUDE AI/JUCE"; do
    if [ -n "$d" ] && [ -f "$d/CMakeLists.txt" ] && [ -d "$d/modules/juce_core" ]; then echo "$d"; return; fi
  done
  mdfind -name juce_core.h 2>/dev/null | grep "/modules/juce_core/juce_core.h$" | head -1 | sed 's#/modules/juce_core/juce_core.h##'
}
JUCE_PATH="$(find_juce)"
if [ -n "$JUCE_PATH" ]; then
  VER=$(grep -m1 "version:" "$JUCE_PATH/modules/juce_core/juce_core.h" | awk '{print $2}')
  echo "JUCE found: $JUCE_PATH (version $VER)"
  if [ "${VER%%.*}" -lt 8 ] 2>/dev/null; then
    echo "JUCE $VER is older than 8 -> using JUCE 8 from GitHub instead"; JUCE_PATH=""
  fi
else
  echo "JUCE not found locally -> JUCE 8 will be downloaded from GitHub"
fi

# --- configure + build ---------------------------------------------------------------
ARGS=(-S . -B build -DCMAKE_BUILD_TYPE=Release)
[ -n "$JUCE_PATH" ] && ARGS+=("-DJUCE_DIR=$JUCE_PATH")
echo "--- cmake configure"
cmake "${ARGS[@]}" || { echo "### BUILD FAILED (configure)"; exit 1; }
echo "--- cmake build"
cmake --build build --config Release -j"$(sysctl -n hw.ncpu)" || { echo "### BUILD FAILED (compile)"; exit 1; }

# --- install into the user plugin folders ---------------------------------------------
ART="build/SirMichVocalStrip_artefacts/Release"
NAME="Sir Mich Vocal Chain"
VST3_DIR="$HOME/Library/Audio/Plug-Ins/VST3"
AU_DIR="$HOME/Library/Audio/Plug-Ins/Components"
mkdir -p "$VST3_DIR" "$AU_DIR"
echo "--- install"
ditto "$ART/VST3/$NAME.vst3"     "$VST3_DIR/$NAME.vst3"     && echo "VST3 -> $VST3_DIR/$NAME.vst3"
ditto "$ART/AU/$NAME.component"  "$AU_DIR/$NAME.component"  && echo "AU   -> $AU_DIR/$NAME.component"
echo "Standalone app: $PWD/$ART/Standalone/$NAME.app"
killall -9 AudioComponentRegistrar 2>/dev/null   # refresh the AU cache

if [ -e "/Library/Audio/Plug-Ins/VST3/$NAME.vst3" ]; then
  echo ""
  echo "!!! An OLD build exists in /Library/Audio/Plug-Ins/VST3/$NAME.vst3 (system folder)."
  echo "!!! Remove it so your DAW does not load the old version:"
  echo "!!!   sudo rm -rf \"/Library/Audio/Plug-Ins/VST3/$NAME.vst3\" \"/Library/Audio/Plug-Ins/Components/$NAME.component\""
fi

OLD="Sir Mich Vocal Strip"
if [ -e "$VST3_DIR/$OLD.vst3" ] || [ -e "$AU_DIR/$OLD.component" ]; then
  echo ""
  echo "!!! The plug-in was renamed to \"$NAME\". The old \"$OLD\" copies are still installed"
  echo "!!! (same plug-in ID, so the DAW may show it twice). Remove them with:"
  echo "!!!   rm -rf \"$VST3_DIR/$OLD.vst3\" \"$AU_DIR/$OLD.component\""
fi

echo ""
echo "=== BUILD OK ==="
