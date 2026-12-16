/* SPDX-License-Identifier: MPL-2.0 */
// Standalone-only custom JUCE application providing optimal low-latency first-launch audio setup
// (ASIO -> WASAPI Low Latency -> WASAPI Exclusive on Windows; CoreAudio on macOS; JACK -> ALSA on Linux),
// automatic driver fallback recovery, and StandaloneAudioBridge registration for Embedded Audio Settings.
// MUST ONLY be attached to <Target>_Standalone with JUCE_USE_CUSTOM_PLUGIN_STANDALONE_APP=1.

#if defined(JucePlugin_Build_Standalone) && JucePlugin_Build_Standalone

#include "StandaloneAudioBridge.h"
#include <juce_core/juce_core.h>
#include <juce_data_structures/juce_data_structures.h>
#include <juce_events/juce_events.h>
#include <juce_graphics/juce_graphics.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_gui_extra/juce_gui_extra.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_audio_plugin_client/detail/juce_CheckSettingMacros.h>
#include <juce_audio_plugin_client/Standalone/juce_StandaloneFilterWindow.h>

namespace suite
{

namespace
{

void configureOptimalLowLatencyDriver(juce::AudioDeviceManager &dm)
{
    static constexpr const char *kPreferredDrivers[] = {
#if JUCE_WINDOWS
        "ASIO",
        "Windows Audio (Low Latency Mode)",
        "Windows Audio (Exclusive Mode)",
        "Windows Audio",
        "DirectSound"
#elif JUCE_MAC
        "CoreAudio"
#elif JUCE_LINUX || JUCE_BSD
        "JACK",
        "ALSA"
#else
        ""
#endif
    };

    const auto &types = dm.getAvailableDeviceTypes();
    for (const char *wanted : kPreferredDrivers) {
        if (wanted[0] == '\0')
            continue;
        for (auto *type : types) {
            if (type == nullptr || type->getTypeName() != wanted)
                continue;
            type->scanForDevices();
            const auto outputs = type->getDeviceNames(false);
            if (outputs.isEmpty())
                continue;

            dm.setCurrentAudioDeviceType(type->getTypeName(), true);
            auto setup = dm.getAudioDeviceSetup();
            if (setup.outputDeviceName.isEmpty())
                setup.outputDeviceName = outputs[0];

            if (auto *cur = dm.getCurrentAudioDevice()) {
                const auto sizes = cur->getAvailableBufferSizes();
                int chosen = 0;
                for (int s : sizes) {
                    if (s <= 128 && s > chosen)
                        chosen = s;
                }
                if (chosen == 0 && !sizes.isEmpty())
                    chosen = sizes[0];
                if (chosen > 0)
                    setup.bufferSize = chosen;
            } else {
                setup.bufferSize = 128;
            }

            if (dm.setAudioDeviceSetup(setup, true).isEmpty() && dm.getCurrentAudioDevice() != nullptr)
                return;
        }
    }

    // Fallback to JUCE default if all preferred low-latency drivers failed to open
    if (dm.getCurrentAudioDevice() == nullptr)
        dm.initialiseWithDefaultDevices(0, 2);
}

void ensureActiveAudioDeviceWithRecovery(juce::AudioDeviceManager &dm, juce::PropertySet *settings)
{
    const bool hasSavedAudioSetup = (settings != nullptr && settings->getXmlValue("audioSetup") != nullptr);
    if (!hasSavedAudioSetup) {
        configureOptimalLowLatencyDriver(dm);
        return;
    }
    // If saved audio device is missing/unplugged, recover automatically without dropping plugin state
    if (dm.getCurrentAudioDevice() == nullptr)
        configureOptimalLowLatencyDriver(dm);
}

} // namespace

class LowLatencyStandaloneApp final : public juce::JUCEApplication
{
public:
    LowLatencyStandaloneApp()
    {
        juce::PropertiesFile::Options options;
        options.applicationName = juce::CharPointer_UTF8(JucePlugin_Name);
        options.filenameSuffix = ".settings";
        options.osxLibrarySubFolder = "Application Support";
#if JUCE_LINUX || JUCE_BSD
        options.folderName = "~/.config";
#else
        options.folderName = "";
#endif
        appProperties_.setStorageParameters(options);
    }

    const juce::String getApplicationName() override { return juce::CharPointer_UTF8(JucePlugin_Name); }
    const juce::String getApplicationVersion() override { return JucePlugin_VersionString; }
    bool moreThanOneInstanceAllowed() override { return true; }
    void anotherInstanceStarted(const juce::String &) override {}

    std::unique_ptr<juce::StandalonePluginHolder> createPluginHolder()
    {
#ifdef JucePlugin_PreferredChannelConfigurations
        constexpr juce::StandalonePluginHolder::PluginInOuts channels[]{JucePlugin_PreferredChannelConfigurations};
        const juce::Array<juce::StandalonePluginHolder::PluginInOuts> channelConfig(
            channels, juce::numElementsInArray(channels));
#else
        const juce::Array<juce::StandalonePluginHolder::PluginInOuts> channelConfig;
#endif
        auto *userSettings = appProperties_.getUserSettings();
        auto holder = std::make_unique<juce::StandalonePluginHolder>(
            userSettings, false, juce::String{}, nullptr, channelConfig, false);
        ensureActiveAudioDeviceWithRecovery(holder->deviceManager, userSettings);
        StandaloneAudioBridge::instance().setDeviceManager(&holder->deviceManager);
        return holder;
    }

    juce::StandaloneFilterWindow *createWindow()
    {
        if (juce::Desktop::getInstance().getDisplays().displays.isEmpty())
            return nullptr;
        return new juce::StandaloneFilterWindow(
            getApplicationName(),
            juce::LookAndFeel::getDefaultLookAndFeel().findColour(juce::ResizableWindow::backgroundColourId),
            createPluginHolder());
    }

    void initialise(const juce::String &) override
    {
        mainWindow_ = juce::rawToUniquePtr(createWindow());
        if (mainWindow_ != nullptr) {
            mainWindow_->setVisible(true);
            return;
        }
        pluginHolder_ = createPluginHolder();
    }

    void shutdown() override
    {
        StandaloneAudioBridge::instance().stopRecordingWav();
        StandaloneAudioBridge::instance().setDeviceManager(nullptr);
        pluginHolder_.reset();
        mainWindow_.reset();
        appProperties_.saveIfNeeded();
    }

    void systemRequestedQuit() override
    {
        if (pluginHolder_ != nullptr)
            pluginHolder_->savePluginState();
        if (mainWindow_ != nullptr && mainWindow_->pluginHolder != nullptr)
            mainWindow_->pluginHolder->savePluginState();

        if (juce::ModalComponentManager::getInstance()->cancelAllModalComponents()) {
            juce::Timer::callAfterDelay(100, []() {
                if (auto *app = juce::JUCEApplicationBase::getInstance())
                    app->systemRequestedQuit();
            });
            return;
        }
        quit();
    }

private:
    juce::ApplicationProperties appProperties_;
    std::unique_ptr<juce::StandaloneFilterWindow> mainWindow_;
    std::unique_ptr<juce::StandalonePluginHolder> pluginHolder_;
};

} // namespace suite

JUCE_CREATE_APPLICATION_DEFINE(suite::LowLatencyStandaloneApp)

#endif
