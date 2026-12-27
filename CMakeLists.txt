# OpenAM-SX240 — Hardware-Level SX-240 Synthesizer Emulator (VST3 / AU / LV2 / Standalone)
cmake_minimum_required(VERSION 3.22)

if(APPLE)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "")
    if(NOT CMAKE_OSX_ARCHITECTURES)
        set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64" CACHE STRING "" FORCE)
    endif()
endif()
if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" SX240_VERSION LIMIT_COUNT 1)
string(STRIP "${SX240_VERSION}" SX240_VERSION)

project(OpenAMSX240 VERSION ${SX240_VERSION} LANGUAGES C CXX)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
add_compile_options($<$<AND:$<CXX_COMPILER_ID:MSVC>,$<COMPILE_LANGUAGE:CXX>>:/Zc:lambda>)

include(CTest)
enable_testing()
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/OpenAMSuite.cmake)

# Pure C++17 hardware emulator + analog DSP core (no JUCE dependency)
add_library(sx240_core STATIC
    emu/Cpu8051.cpp
    emu/Sx240Board.cpp
    dsp/AnalogEngine.cpp)
set_target_properties(sx240_core PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(MSVC)
    target_include_directories(sx240_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_options(sx240_core PRIVATE /O2 /W3)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        target_compile_options(sx240_core PRIVATE /clang:-O3)
    endif()
else()
    # Use -iquote so repo root's VERSION file never shadows C++ <version> on case-insensitive macOS
    target_compile_options(sx240_core PUBLIC "SHELL:-iquote ${CMAKE_CURRENT_SOURCE_DIR}")
    target_compile_options(sx240_core PRIVATE -O3 -Wall -Wextra)
endif()

# Headless hardware & CPU unit tests
option(SX240_BUILD_TESTS "Build 8051 CPU and SX-240 hardware tests" ON)
if(SX240_BUILD_TESTS)
    add_executable(test_8051 tests/test_8051.cpp)
    target_link_libraries(test_8051 PRIVATE sx240_core)
    add_test(NAME sx240_cpu_8051 COMMAND test_8051)

    add_executable(test_analog_circuits tests/test_analog_circuits.cpp)
    target_link_libraries(test_analog_circuits PRIVATE sx240_core)
    add_test(NAME sx240_analog_circuits COMMAND test_analog_circuits)

    add_executable(test_presets tests/test_presets.cpp)
    target_link_libraries(test_presets PRIVATE sx240_core)
    add_test(NAME sx240_presets
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        COMMAND test_presets)

    add_executable(test_sx240_hw tests/test_sx240_hw.cpp)
    target_link_libraries(test_sx240_hw PRIVATE sx240_core)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/roms/sx240mst.bin")
        add_test(NAME sx240_hw_rom_tests
            WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
            COMMAND test_sx240_hw)
    endif()
endif()

option(SX240_BUILD_PLUGIN "Build JUCE VST3 / Standalone plugin" ON)
if(SX240_BUILD_PLUGIN)
    set(SX240_JUCE_DIR "" CACHE PATH "Path to local JUCE 8 checkout (empty: fetch from GitHub)")
    if(SX240_JUCE_DIR)
        add_subdirectory(${SX240_JUCE_DIR} juce)
    else()
        include(FetchContent)
        FetchContent_Declare(juce
            GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
            GIT_TAG 8.0.9
            GIT_SHALLOW TRUE)
        FetchContent_MakeAvailable(juce)
    endif()

    set(SX240_FORMATS "" CACHE STRING "Plugin formats (default: VST3 Standalone; AU on macOS; LV2 on Linux)")
    if(SX240_FORMATS)
        set(FORMATS ${SX240_FORMATS})
    else()
        set(FORMATS VST3 Standalone)
        if(APPLE)
            list(APPEND FORMATS AU)
        elseif(UNIX)
            list(APPEND FORMATS LV2)
        endif()
    endif()

    juce_add_plugin(OpenAMSX240
        PRODUCT_NAME "OpenAM-SX240"
        COMPANY_NAME "Alan Marcero"
        BUNDLE_ID "com.alanmarcero.openamsx240"
        PLUGIN_MANUFACTURER_CODE Amrc
        PLUGIN_CODE S240
        FORMATS ${FORMATS}
        IS_SYNTH TRUE
        NEEDS_MIDI_INPUT TRUE
        NEEDS_MIDI_OUTPUT TRUE
        IS_MIDI_EFFECT FALSE
        EDITOR_WANTS_KEYBOARD_FOCUS FALSE
        COPY_PLUGIN_AFTER_BUILD FALSE
        VST3_CATEGORIES Instrument Synth
        AU_MAIN_TYPE kAudioUnitType_MusicDevice
        LV2URI "https://github.com/alanmarcero/OpenAM-SX240"
        ICON_BIG "${CMAKE_CURRENT_SOURCE_DIR}/assets/icon.png"
        MICROPHONE_PERMISSION_ENABLED FALSE)

    juce_add_binary_data(OpenAMSX240Presets
        SOURCES
            presets/Alan_M_SX240_Bank_A.syx)

    set(SX240_PLUGIN_SOURCES
        src/PluginProcessor.cpp
        src/PluginEditor.cpp
        src/ui/Sx240Panel.cpp)

    target_sources(OpenAMSX240 PRIVATE ${SX240_PLUGIN_SOURCES})
    target_include_directories(OpenAMSX240 PRIVATE src)
    target_compile_definitions(OpenAMSX240 PUBLIC
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_VST3_CAN_REPLACE_VST2=0
        JUCE_DISPLAY_SPLASH_SCREEN=0
        JUCE_REPORT_APP_USAGE=0)
    if(MSVC)
        target_compile_options(OpenAMSX240 PRIVATE /O2)
        if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
            target_compile_options(OpenAMSX240 PRIVATE /clang:-O3)
        endif()
    endif()
    target_link_libraries(OpenAMSX240
        PRIVATE
            sx240_core
            OpenAMSX240Presets
            juce::juce_audio_utils
            juce::juce_gui_extra
            $<$<PLATFORM_ID:Linux>:atomic>
        PUBLIC
            juce::juce_recommended_config_flags)

    openam_configure_audio_drivers(OpenAMSX240)
    openam_attach_low_latency_standalone(OpenAMSX240 "${CMAKE_CURRENT_SOURCE_DIR}/src/suite/LowLatencyStandaloneApp.cpp")
    openam_add_clap_target(OpenAMSX240 "com.alanmarcero.openamsx240" instrument synthesizer polyphonic stereo)
    openam_sign_macos_bundles(OpenAMSX240)

    option(SX240_SNAPSHOT "Build headless UI screenshot and verification tool" ON)
    if(SX240_SNAPSHOT)
        juce_add_console_app(OpenAmSx240Shot PRODUCT_NAME "OpenAmSx240Shot")
        target_sources(OpenAmSx240Shot PRIVATE tools/snapshot.cpp ${SX240_PLUGIN_SOURCES})
        target_include_directories(OpenAmSx240Shot PRIVATE src)
        target_compile_definitions(OpenAmSx240Shot PRIVATE
            JUCE_WEB_BROWSER=0
            JUCE_USE_CURL=0
            JUCE_DISPLAY_SPLASH_SCREEN=0
            JUCE_REPORT_APP_USAGE=0
            JUCE_STANDALONE_APPLICATION=1
            JucePlugin_Build_Standalone=0
            JucePlugin_VersionString="${SX240_VERSION}"
            JUCE_MODAL_LOOPS_PERMITTED=1)
        target_link_libraries(OpenAmSx240Shot PRIVATE
            sx240_core
            OpenAMSX240Presets
            juce::juce_audio_utils
            juce::juce_gui_extra
            $<$<PLATFORM_ID:Linux>:atomic>
            juce::juce_recommended_config_flags)
        if(MSVC)
            target_link_options(OpenAmSx240Shot PRIVATE /STACK:16777216)
        endif()
        add_test(NAME sx240_ui_suite_checks COMMAND OpenAmSx240Shot --verify-ui)
    endif()
endif()
