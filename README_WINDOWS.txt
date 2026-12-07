Sir Mich Vocal Strip - wersja na Windows (VST3 + Standalone)
=============================================================

Co trzeba zainstalowac (jednorazowo, wszystko darmowe):
  1. Visual Studio 2022 Community (lub "Build Tools for Visual Studio")
     https://visualstudio.microsoft.com/downloads/
     W instalatorze zaznacz: "Desktop development with C++" (Programowanie aplikacji klasycznych w C++).
     CMake jest w tym pakiecie - nie trzeba go instalowac osobno.
  2. Git: https://git-scm.com/download/win  (domyslne opcje)
     Git jest potrzebny tylko po to, zeby build pobral JUCE 8. Jesli masz folder JUCE 8,
     wystarczy polozyc go obok tego pliku pod nazwa "JUCE" - wtedy Git nie jest potrzebny.
  3. Internet przy pierwszym buildzie (JUCE z GitHuba, WebView2 SDK z NuGet).

Budowanie:
  Kliknij dwa razy build_windows.bat. Pierwszy build trwa kilka-kilkanascie minut.
  Na koncu zobaczysz "BUILD OK" albo "BUILD FAILED"; pelny zapis jest w build_win.log.

Gdzie laduje wtyczka:
  - VST3: C:\Program Files\Common Files\VST3\Sir Mich Vocal Strip.vst3
    (jesli plik .bat nie byl uruchomiony jako administrator, trafia do
     %LOCALAPPDATA%\Programs\Common\VST3 - wtedy dodaj ten folder w DAW albo uruchom .bat
     prawym przyciskiem -> "Uruchom jako administrator").
  - Standalone: build-win\SirMichVocalStrip_artefacts\Release\Standalone\Sir Mich Vocal Strip.exe

Uwagi:
  - Interfejs dziala na Microsoft Edge WebView2 - jest wbudowany w Windows 10/11.
    Na starym Windows 10 bez niego: https://developer.microsoft.com/microsoft-edge/webview2/
  - Na Windows nie ma formatu AU (to format tylko macOS) ani narzedzi pomiarowych (measure.sh).
  - DSP jest ten sam co na Macu - presety i sesje VST3 sa zgodne miedzy systemami.
