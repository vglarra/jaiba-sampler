cmake_minimum_required(VERSION 3.22)

project(JaibaSampler VERSION 1.0.0)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Just add JUCE as a subdirectory - that's ALL you need!
# This single line gives you access to all JUCE CMake commands
add_subdirectory(lib/JUCE)

# Create your application
juce_add_gui_app(JaibaSampler
    PRODUCT_NAME "JaibaSampler"
    COMPANY_NAME "Jaiba"
    VERSION ${PROJECT_VERSION}
)

# Add your source files
target_sources(JaibaSampler
    PRIVATE
        src/Main.cpp
        src/MainComponent.cpp
        src/MainComponent.h
        src/SampleCard.h
        src/UIComponents.cpp
        src/UIComponents.h
        src/ConfigurationManager.h
        src/MidiActivityLight.h
        src/InputRecorder.h
        src/InputMeter.h
        src/MonitorRouting.h
        src/LiveWaveform.h
        src/HexPadGrid.h
        src/PadGridView.h
        src/LooperEngine.h
        src/LoopTempoEstimator.h
        src/LooperControlPanel.h
        src/LoopTrackWaveform.h
        src/LooperLibrary.h
        src/LooperStorage.h
        src/Sequencer.h
        src/SequencerGrid.h
        src/SequencerEngine.h
        src/X11Fullscreen.cpp
        src/X11Fullscreen.h
)

# Link required JUCE modules
target_link_libraries(JaibaSampler
    PRIVATE
        juce::juce_audio_basics
        juce::juce_audio_devices
        juce::juce_audio_formats
        juce::juce_audio_utils
        juce::juce_dsp
        juce::juce_gui_basics
        juce::juce_gui_extra
)

# This app uses no WebBrowserComponent and no JUCE network (curl) APIs.
# JUCE enables JUCE_WEB_BROWSER / JUCE_USE_CURL by default on Linux, which would
# pull in webkit2gtk/GTK headers and libcurl; disabling them keeps the Linux
# build lean and portable. Harmless on other platforms (flags unused there).
target_compile_definitions(JaibaSampler
    PRIVATE
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
)

# Add Windows-specific libraries HERE (after JUCE modules)
if (WIN32)
    target_link_libraries(JaibaSampler PRIVATE vfw32.lib)
endif()

# Linux: link X11 so the app can send a real _NET_WM_STATE_FULLSCREEN request
# (JUCE's setFullScreen only maximises a native-titlebar window on Linux).
if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_package(X11 REQUIRED)
    target_link_libraries(JaibaSampler PRIVATE X11::X11)
endif()

# Generate JUCE header
juce_generate_juce_header(JaibaSampler)