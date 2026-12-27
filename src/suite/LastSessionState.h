/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <atomic>
#include <cstdint>
#include <vector>

namespace suite
{

// Persists a plugin's most recent full state (settings, active patch, and live edits)
// to user app-data so both the VSTi (on DAW reset/new session) and the Standalone app
// (on restart, including crash recovery) recall where the user left off.
// Saved DAW projects still override this cleanly via setStateInformation().
// Uses InterProcessLock + atomic TemporaryFile swap so concurrent DAW instances never corrupt state.
class LastSessionState final : private juce::AudioProcessorParameter::Listener,
                               private juce::AudioProcessorListener,
                               private juce::Timer
{
public:
    class ScopedSuppression final
    {
    public:
        explicit ScopedSuppression(LastSessionState &owner) noexcept : owner_(&owner)
        {
            owner_->suppressDepth_.fetch_add(1, std::memory_order_acq_rel);
        }

        ~ScopedSuppression()
        {
            if (owner_ != nullptr)
                owner_->suppressDepth_.fetch_sub(1, std::memory_order_acq_rel);
        }

        ScopedSuppression(const ScopedSuppression &) = delete;
        ScopedSuppression &operator=(const ScopedSuppression &) = delete;

        ScopedSuppression(ScopedSuppression &&other) noexcept : owner_(other.owner_)
        {
            other.owner_ = nullptr;
        }

    private:
        LastSessionState *owner_ = nullptr;
    };

    LastSessionState(juce::AudioProcessor &processor, juce::String pluginFolderName)
        : processor_(processor),
          pluginFolderName_(std::move(pluginFolderName)),
          enabled_(processor.wrapperType != juce::AudioProcessor::wrapperType_Undefined
                   && !isPluginHelperProcess())
    {
    }

    ~LastSessionState() override
    {
        shutdown();
    }

    // Call at the very end of the AudioProcessor constructor after all parameters,
    // banks/presets, and default state are initialized.
    void initialize()
    {
        if (initialized_)
            return;
        initialized_ = true;
        attachListeners();
        restoreIfAvailable();
        dirty_.store(false, std::memory_order_release);
        lastObservedGen_ = changeGeneration_.load(std::memory_order_acquire);
        startAutosaveTimerIfNeeded();
    }

    // Call as the first line of ~AudioProcessor() while all processor state is still valid.
    void shutdown()
    {
        if (shutDown_)
            return;
        shutDown_ = true;
        stopTimer();
        flushIfDirty();
        detachListeners();
    }

    ScopedSuppression suppressMarkingDirty() noexcept
    {
        return ScopedSuppression(*this);
    }

    // Lock-free and allocation-free: safe to call from UI or audio threads.
    void markDirty() noexcept
    {
        if (!enabled_.load(std::memory_order_relaxed))
            return;
        if (suppressDepth_.load(std::memory_order_acquire) > 0)
            return;
        changeGeneration_.fetch_add(1, std::memory_order_relaxed);
        dirty_.store(true, std::memory_order_release);
    }

    // Check at the top of AudioProcessor::setStateInformation().
    // In Standalone mode, JUCE's StandalonePluginHolder::reloadPluginState() runs right after
    // construction using <Name>.settings ("filterState"), which is only updated on clean quit.
    // If our crash-safe auto-save file is strictly newer, keep the auto-saved state.
    bool shouldIgnoreIncomingState()
    {
        if (inStartupRestore_)
            return false;
        if (!standaloneInitReloadPending_)
            return false;

        standaloneInitReloadPending_ = false;
        if (!restoredFromDisk_ || processor_.getActiveEditor() != nullptr)
            return false;

        const auto settingsFile = standaloneSettingsFile();
        if (settingsFile.existsAsFile()
            && restoredFileTimeMs_ > settingsFile.getLastModificationTime().toMilliseconds()) {
            return true;
        }
        return false;
    }

    // Call at the end of AudioProcessor::setStateInformation() AFTER the ScopedSuppression
    // guard has gone out of scope. If the user explicitly loaded a preset/state while the
    // UI is open, persist that as the new last session state.
    void onExternalStateRestored()
    {
        if (!inStartupRestore_ && processor_.getActiveEditor() != nullptr)
            markDirty();
    }

    bool restoreIfAvailable()
    {
        if (!enabled_.load(std::memory_order_relaxed))
            return false;

        const auto file = storageFile();
        juce::MemoryBlock data;
        int64_t modTimeMs = 0;
        {
            juce::InterProcessLock ipcLock(lockNameFor(file));
            if (!ipcLock.enter(250))
                return false;
            if (!file.existsAsFile())
                return false;
            if (!file.loadFileAsData(data) || data.getSize() == 0)
                return false;
            modTimeMs = file.getLastModificationTime().toMilliseconds();
        }

        const ScopedSuppression guard(*this);
        inStartupRestore_ = true;
        processor_.setStateInformation(data.getData(), static_cast<int>(data.getSize()));
        inStartupRestore_ = false;

        restoredFromDisk_ = true;
        restoredFileTimeMs_ = modTimeMs;
        standaloneInitReloadPending_ = (processor_.wrapperType == juce::AudioProcessor::wrapperType_Standalone);
        dirty_.store(false, std::memory_order_release);
        lastObservedGen_ = changeGeneration_.load(std::memory_order_acquire);
        return true;
    }

    void flushIfDirty()
    {
        if (!enabled_.load(std::memory_order_relaxed))
            return;
        if (!dirty_.load(std::memory_order_acquire))
            return;
        saveNow();
    }

    void saveNow()
    {
        if (!enabled_.load(std::memory_order_relaxed))
            return;
        const uint64_t genBefore = changeGeneration_.load(std::memory_order_acquire);
        juce::MemoryBlock data;
        processor_.getStateInformation(data);
        if (data.getSize() == 0)
            return;

        const auto file = storageFile();
        file.getParentDirectory().createDirectory();

        bool written = false;
        {
            juce::InterProcessLock ipcLock(lockNameFor(file));
            if (ipcLock.enter(250)) {
                juce::TemporaryFile tmp(file);
                if (tmp.getFile().replaceWithData(data.getData(), data.getSize()))
                    written = tmp.overwriteTargetFileWithTemporary();
            }
        }

        pendingTicks_ = 0;
        if (written && changeGeneration_.load(std::memory_order_acquire) == genBefore)
            dirty_.store(false, std::memory_order_release);
    }

    juce::File storageFile() const
    {
        if (overrideFile_ != juce::File())
            return overrideFile_;
        const juce::String fileName =
            (processor_.wrapperType == juce::AudioProcessor::wrapperType_Standalone)
                ? "last-state-standalone.bin"
                : "last-state-plugin.bin";
        return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
            .getChildFile(pluginFolderName_)
            .getChildFile(fileName);
    }

    // Isolated testing helper: enables persistence against a caller-supplied temp file
    // without ever touching the user's real AppData directory.
    void enableForTesting(const juce::File &file)
    {
        stopTimer();
        overrideFile_ = file;
        enabled_.store(true, std::memory_order_release);
        if (!initialized_) {
            initialized_ = true;
            attachListeners();
        }
        restoreIfAvailable();
        dirty_.store(false, std::memory_order_release);
        lastObservedGen_ = changeGeneration_.load(std::memory_order_acquire);
    }

    bool isDirty() const noexcept { return dirty_.load(std::memory_order_acquire); }

    // LowLatencyStandaloneApp.cpp writes this file with the same options.
    juce::File standaloneSettingsFile() const
    {
        juce::PropertiesFile::Options options;
        options.applicationName = pluginFolderName_;
        options.filenameSuffix = ".settings";
        options.osxLibrarySubFolder = "Application Support";
        return options.getDefaultFile();
    }

    // Validators and test hosts must not write the user's last session.
    static bool isPluginHelperProcessName(const juce::String &exeLower)
    {
        return exeLower.contains("vst3_helper")
            || exeLower.contains("lv2_helper")
            || exeLower == "auval"
            || exeLower == "auvaltool"
            || exeLower.contains("pluginval")
            || exeLower.contains("vst3plugintesthost")
            || exeLower == "python"
            || exeLower.startsWith("python3")
            || exeLower == "pythonw"
            || exeLower.startsWith("pythonw3");
    }

private:
    static bool isPluginHelperProcess()
    {
        const auto exe = juce::File::getSpecialLocation(juce::File::hostApplicationPath)
                             .getFileNameWithoutExtension()
                             .toLowerCase();
        return isPluginHelperProcessName(exe);
    }

    static juce::String lockNameFor(const juce::File &file)
    {
        const auto h = static_cast<uint64_t>(file.getFullPathName().hashCode64());
        return "OpenAMSuite_Session_" + juce::String::toHexString(static_cast<juce::int64>(h));
    }

    void attachListeners()
    {
        if (listenersAttached_)
            return;
        listenersAttached_ = true;
        processor_.addListener(this);
        const auto &params = processor_.getParameters();
        attachedParams_.reserve(static_cast<size_t>(params.size()));
        for (auto *p : params) {
            if (p == nullptr)
                continue;
            p->addListener(this);
            attachedParams_.push_back(p);
        }
    }

    void detachListeners()
    {
        if (!listenersAttached_)
            return;
        listenersAttached_ = false;
        for (auto *p : attachedParams_) {
            if (p != nullptr)
                p->removeListener(this);
        }
        attachedParams_.clear();
        processor_.removeListener(this);
    }

    void startAutosaveTimerIfNeeded()
    {
        if (!enabled_.load(std::memory_order_relaxed))
            return;
        if (juce::MessageManager::getInstanceWithoutCreating() != nullptr)
            startTimer(400);
    }

    void parameterValueChanged(int, float) override { markDirty(); }
    void parameterGestureChanged(int, bool gestureIsStarting) override
    {
        if (gestureIsStarting) {
            activeGestures_.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        int cur = activeGestures_.load(std::memory_order_relaxed);
        while (cur > 0 && !activeGestures_.compare_exchange_weak(cur, cur - 1, std::memory_order_relaxed)) {}
    }
    void audioProcessorParameterChanged(juce::AudioProcessor *, int, float) override {}

    void audioProcessorChanged(juce::AudioProcessor *, const ChangeDetails &details) override
    {
        if (details.programChanged || details.nonParameterStateChanged)
            markDirty();
    }

    void timerCallback() override
    {
        if (!enabled_.load(std::memory_order_relaxed))
            return;
        if (!dirty_.load(std::memory_order_acquire)) {
            pendingTicks_ = 0;
            return;
        }
        const uint64_t gen = changeGeneration_.load(std::memory_order_acquire);
        const bool dragging = activeGestures_.load(std::memory_order_relaxed) > 0;
        if (dragging && pendingTicks_ < 25) {
            lastObservedGen_ = gen;
            ++pendingTicks_;
            return;
        }
        if (gen != lastObservedGen_) {
            lastObservedGen_ = gen;
            if (++pendingTicks_ < 5)
                return;
        }
        saveNow();
    }

    juce::AudioProcessor &processor_;
    juce::String pluginFolderName_;
    juce::File overrideFile_;
    std::vector<juce::AudioProcessorParameter *> attachedParams_;

    std::atomic<bool> enabled_{false};
    std::atomic<bool> dirty_{false};
    std::atomic<int> suppressDepth_{0};
    std::atomic<int> activeGestures_{0};
    std::atomic<uint64_t> changeGeneration_{0};

    uint64_t lastObservedGen_ = 0;
    int pendingTicks_ = 0;
    int64_t restoredFileTimeMs_ = 0;
    bool initialized_ = false;
    bool listenersAttached_ = false;
    bool shutDown_ = false;
    bool inStartupRestore_ = false;
    bool restoredFromDisk_ = false;
    bool standaloneInitReloadPending_ = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(LastSessionState)
};

} // namespace suite
