# SPDX-License-Identifier: MPL-2.0
# Shared OpenAM Suite CMake module:
# - Windows ASIO SDK opt-in (-DOPENAM_ASIO_SDK_DIR / -DASIO_SDK_DIR / $ENV{ASIO_SDK_DIR})
# - Windows WASAPI + WASAPI Exclusive + DirectSound; Linux ALSA + auto-detected JACK
# - CLAP format via free-audio/clap-juce-extensions (-DOPENAM_CLAP_DIR / -DOPENAM_BUILD_CLAP=ON)
# - Link-safe Low-Latency Standalone custom app attached ONLY to <Target>_Standalone
# - macOS ad-hoc bundle signing across VST3, AU, CLAP, and Standalone

option(OPENAM_BUILD_CLAP "Build CLAP plugin format via clap-juce-extensions" ON)
set(OPENAM_CLAP_DIR "" CACHE PATH "Local path to clap-juce-extensions checkout")
set(OPENAM_ASIO_SDK_DIR "" CACHE PATH "Optional Steinberg ASIO SDK root directory (Windows)")
option(OPENAM_ENABLE_JACK "Enable Linux JACK audio driver when libjack is available" ON)

function(openam_configure_audio_drivers TARGET_NAME)
    if(WIN32)
        set(_asio_dir "${OPENAM_ASIO_SDK_DIR}")
        if(NOT _asio_dir AND DEFINED ASIO_SDK_DIR AND ASIO_SDK_DIR)
            set(_asio_dir "${ASIO_SDK_DIR}")
        endif()
        if(NOT _asio_dir AND DEFINED ENV{ASIO_SDK_DIR} AND NOT "$ENV{ASIO_SDK_DIR}" STREQUAL "")
            set(_asio_dir "$ENV{ASIO_SDK_DIR}")
        endif()

        target_compile_definitions(${TARGET_NAME} PUBLIC
            JUCE_WASAPI=1
            JUCE_WASAPI_EXCLUSIVE=1
            JUCE_DIRECTSOUND=1)

        if(_asio_dir AND EXISTS "${_asio_dir}/common/asio.h")
            message(STATUS "[OpenAMSuite] Enabling Windows ASIO SDK from: ${_asio_dir}")
            target_include_directories(${TARGET_NAME} PRIVATE "${_asio_dir}/common")
            target_compile_definitions(${TARGET_NAME} PUBLIC JUCE_ASIO=1)
        else()
            message(STATUS "[OpenAMSuite] Windows ASIO SDK not found (pass -DOPENAM_ASIO_SDK_DIR=<path> to enable); building with WASAPI Low-Latency & Exclusive enabled.")
            target_compile_definitions(${TARGET_NAME} PUBLIC JUCE_ASIO=0)
        endif()
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_compile_definitions(${TARGET_NAME} PUBLIC JUCE_ALSA=1)
        set(_jack_enabled 0)
        if(OPENAM_ENABLE_JACK)
            find_package(PkgConfig QUIET)
            if(PkgConfig_FOUND)
                pkg_check_modules(_OPENAM_JACK QUIET jack)
                if(_OPENAM_JACK_FOUND)
                    set(_jack_enabled 1)
                endif()
            endif()
        endif()
        target_compile_definitions(${TARGET_NAME} PUBLIC JUCE_JACK=${_jack_enabled})
        message(STATUS "[OpenAMSuite] Linux audio drivers: ALSA=1 JACK=${_jack_enabled}")
    endif()
endfunction()

function(openam_attach_low_latency_standalone TARGET_NAME STANDALONE_CPP)
    set(_standalone_target "${TARGET_NAME}_Standalone")
    if(TARGET ${_standalone_target})
        target_sources(${_standalone_target} PRIVATE "${STANDALONE_CPP}")
        target_compile_definitions(${_standalone_target} PRIVATE JUCE_USE_CUSTOM_PLUGIN_STANDALONE_APP=1)
    endif()
endfunction()

function(openam_ensure_clap_available)
    if(NOT OPENAM_BUILD_CLAP)
        return()
    endif()
    if(COMMAND clap_juce_extensions_plugin)
        return()
    endif()

    set(_clap_src "${OPENAM_CLAP_DIR}")
    if(NOT _clap_src AND DEFINED FETCHCONTENT_SOURCE_DIR_CLAP_JUCE_EXTENSIONS AND FETCHCONTENT_SOURCE_DIR_CLAP_JUCE_EXTENSIONS)
        set(_clap_src "${FETCHCONTENT_SOURCE_DIR_CLAP_JUCE_EXTENSIONS}")
    endif()

    if(_clap_src AND EXISTS "${_clap_src}/CMakeLists.txt")
        message(STATUS "[OpenAMSuite] Using local clap-juce-extensions at: ${_clap_src}")
        add_subdirectory("${_clap_src}" "${CMAKE_BINARY_DIR}/clap-juce-extensions" EXCLUDE_FROM_ALL)
    else()
        include(FetchContent)
        FetchContent_Declare(clap_juce_extensions
            GIT_REPOSITORY https://github.com/free-audio/clap-juce-extensions.git
            GIT_TAG main
            GIT_SHALLOW TRUE)
        FetchContent_MakeAvailable(clap_juce_extensions)
    endif()
endfunction()

function(openam_add_clap_target TARGET_NAME CLAP_ID)
    if(NOT OPENAM_BUILD_CLAP)
        return()
    endif()
    openam_ensure_clap_available()
    if(NOT COMMAND clap_juce_extensions_plugin)
        return()
    endif()

    set(_features ${ARGN})
    if(NOT _features)
        set(_features instrument synthesizer stereo)
    endif()

    clap_juce_extensions_plugin(
        TARGET ${TARGET_NAME}
        CLAP_ID "${CLAP_ID}"
        CLAP_FEATURES ${_features})
endfunction()

function(openam_sign_macos_bundles TARGET_NAME)
    if(NOT APPLE)
        return()
    endif()
    foreach(_suffix VST3 AU CLAP Standalone)
        set(_t "${TARGET_NAME}_${_suffix}")
        if(TARGET ${_t})
            add_custom_command(TARGET ${_t} POST_BUILD
                COMMAND codesign --force --deep --sign - "$<TARGET_BUNDLE_DIR:${_t}>"
                COMMENT "Ad-hoc signing ${_t} bundle"
                VERBATIM)
        endif()
    endforeach()
endfunction()
