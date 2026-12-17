cmake_minimum_required(VERSION 3.22)
project(SirMichVocalStrip VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Windows: static MSVC runtime, so the plug-in needs no Visual C++ redistributable on the target PC
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "Minimum macOS version")
if(NOT CMAKE_OSX_ARCHITECTURES)
    set(CMAKE_OSX_ARCHITECTURES "arm64" CACHE STRING "Build architectures" FORCE)
endif()

# --- JUCE: local install (JUCE_DIR) or JUCE 8 from GitHub -------------------
if(DEFINED JUCE_DIR AND EXISTS "${JUCE_DIR}/CMakeLists.txt")
    message(STATUS "Using local JUCE: ${JUCE_DIR}")
    add_subdirectory("${JUCE_DIR}" JUCE)
else()
    message(STATUS "Downloading JUCE 8 from GitHub")
    include(FetchContent)
    FetchContent_Declare(JUCE
        GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
        GIT_TAG 8.0.4
        GIT_SHALLOW TRUE)
    FetchContent_MakeAvailable(JUCE)
endif()

# --- Platform -----------------------------------------------------------------
if(WIN32)
    # WebView2 SDK (Edge/Chromium web view for the GUI): fetched from NuGet once, linked statically
    set(SM_WV2_VER 1.0.2903.40)
    set(SM_WV2_DIR "${CMAKE_BINARY_DIR}/nuget/Microsoft.Web.WebView2.${SM_WV2_VER}")
    if(NOT EXISTS "${SM_WV2_DIR}/build/native/include/WebView2.h")
        message(STATUS "Downloading WebView2 SDK ${SM_WV2_VER} from NuGet")
        file(DOWNLOAD "https://www.nuget.org/api/v2/package/Microsoft.Web.WebView2/${SM_WV2_VER}"
             "${CMAKE_BINARY_DIR}/nuget/webview2.zip" STATUS dl_status TLS_VERIFY ON)
        list(GET dl_status 0 dl_code)
        if(NOT dl_code EQUAL 0)
            message(FATAL_ERROR "WebView2 download failed: ${dl_status}")
        endif()
        file(ARCHIVE_EXTRACT INPUT "${CMAKE_BINARY_DIR}/nuget/webview2.zip" DESTINATION "${SM_WV2_DIR}")
    endif()
    set(JUCE_WEBVIEW2_PACKAGE_LOCATION "${CMAKE_BINARY_DIR}/nuget")
    set(SM_FORMATS VST3 Standalone)
    set(SM_WEBVIEW2 TRUE)
else()
    set(SM_FORMATS VST3 AU Standalone)
    set(SM_WEBVIEW2 FALSE)
endif()

# --- Plugin -----------------------------------------------------------------
juce_add_plugin(SirMichVocalStrip
    COMPANY_NAME "Sir Mich"
    BUNDLE_ID com.sirmich.vocalstrip
    PLUGIN_MANUFACTURER_CODE SrMh
    PLUGIN_CODE SMv2
    FORMATS ${SM_FORMATS}
    PRODUCT_NAME "Sir Mich Vocal Chain"
    IS_SYNTH FALSE
    NEEDS_MIDI_INPUT FALSE
    NEEDS_MIDI_OUTPUT FALSE
    IS_MIDI_EFFECT FALSE
    EDITOR_WANTS_KEYBOARD_FOCUS FALSE
    NEEDS_WEB_BROWSER TRUE
    NEEDS_WEBVIEW2 ${SM_WEBVIEW2}
    COPY_PLUGIN_AFTER_BUILD FALSE
    VST3_CATEGORIES Fx Dynamics EQ
    AU_MAIN_TYPE kAudioUnitType_Effect)

file(GLOB SM_GUI_IMAGES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/Resources/img/*.png" "${CMAKE_CURRENT_SOURCE_DIR}/Resources/img/*.jpg" "${CMAKE_CURRENT_SOURCE_DIR}/Resources/fonts/*.woff2" "${CMAKE_CURRENT_SOURCE_DIR}/Resources/fonts/*.ttf")
juce_add_binary_data(SirMichGUIData SOURCES ${SM_GUI_IMAGES} Resources/index.html Resources/lex224_early.bin Resources/galaxy_spring.bin Resources/saturn_tables.bin)

target_sources(SirMichVocalStrip PRIVATE
    Source/PluginProcessor.cpp
    Source/PluginEditor.cpp)
if(APPLE)
    target_sources(SirMichVocalStrip PRIVATE Source/FocusHelper.mm)
elseif(WIN32)
    target_sources(SirMichVocalStrip PRIVATE Source/FocusHelperWin.cpp)
endif()

target_include_directories(SirMichVocalStrip PRIVATE Source)

target_compile_definitions(SirMichVocalStrip PUBLIC
    JUCE_WEB_BROWSER=1
    $<$<BOOL:${WIN32}>:JUCE_USE_WIN_WEBVIEW2_WITH_STATIC_LINKING=1>
    JUCE_USE_CURL=0
    JUCE_VST3_CAN_REPLACE_VST2=0)

if(MSVC)
    target_compile_options(SirMichVocalStrip PRIVATE /bigobj /utf-8)
endif()

target_link_libraries(SirMichVocalStrip
    PRIVATE
        SirMichGUIData
        juce::juce_audio_utils
        juce::juce_dsp
        juce::juce_gui_extra
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_lto_flags
        juce::juce_recommended_warning_flags)

if(APPLE)
# --- Measurement host (offline renders of reference plug-ins for model fitting) ---
juce_add_console_app(SMMeasure PRODUCT_NAME "smmeasure")
target_sources(SMMeasure PRIVATE Tools/Measure.cpp)
target_compile_definitions(SMMeasure PRIVATE
    JUCE_PLUGINHOST_VST3=1
    JUCE_PLUGINHOST_AU=1
    JUCE_MODAL_LOOPS_PERMITTED=1
    JUCE_USE_CURL=0
    JUCE_WEB_BROWSER=0)
target_link_libraries(SMMeasure PRIVATE
    juce::juce_audio_processors
    juce::juce_audio_utils
    juce::juce_recommended_config_flags)
endif()
