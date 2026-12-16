/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <atomic>
#include <cmath>
#include <mutex>

namespace suite
{

// Link-safe bridge between shared plugin/UI code and the Standalone-only custom app.
// NEVER includes juce_StandaloneFilterWindow.h, so VST3/AU/LV2/CLAP/Shot/test targets link cleanly.
// In plugin/test/shot builds, getDeviceManager() simply returns nullptr.
class StandaloneAudioBridge final
{
public:
    static StandaloneAudioBridge &instance() noexcept
    {
        static StandaloneAudioBridge bridge;
        return bridge;
    }

    void setDeviceManager(juce::AudioDeviceManager *dm) noexcept
    {
        deviceManager_.store(dm, std::memory_order_release);
    }

    juce::AudioDeviceManager *getDeviceManager() const noexcept
    {
        return deviceManager_.load(std::memory_order_acquire);
    }

    bool isStandaloneRuntime() const noexcept
    {
        return getDeviceManager() != nullptr;
    }

    // Safely switches AudioDeviceSetup with automatic rollback to the previous working setup on failure.
    juce::String switchAudioDeviceSafe(const juce::AudioDeviceManager::AudioDeviceSetup &requested,
                                       const juce::String &preferredTypeName = {})
    {
        auto *dm = getDeviceManager();
        if (dm == nullptr)
            return "Audio devices are managed by the host DAW.";

        const juce::String prevType = dm->getCurrentAudioDeviceType();
        const auto prevSetup = dm->getAudioDeviceSetup();

        if (preferredTypeName.isNotEmpty() && preferredTypeName != prevType)
            dm->setCurrentAudioDeviceType(preferredTypeName, true);

        const juce::String err = dm->setAudioDeviceSetup(requested, true);
        if (err.isEmpty())
            return {};

        // Roll back cleanly to last known good device configuration
        if (prevType.isNotEmpty())
            dm->setCurrentAudioDeviceType(prevType, true);
        dm->setAudioDeviceSetup(prevSetup, true);
        return err;
    }

    // Quick buffer-size preset switcher with rollback safety (32, 64, 128, 256, 512).
    juce::String setBufferSizeSafe(int bufferSizeSamples)
    {
        auto *dm = getDeviceManager();
        if (dm == nullptr)
            return "Audio devices are managed by the host DAW.";
        auto setup = dm->getAudioDeviceSetup();
        setup.bufferSize = bufferSizeSamples;
        return switchAudioDeviceSafe(setup);
    }

    // Live round-trip latency readout in milliseconds (0.0 when unavailable).
    double currentRoundTripLatencyMs() const noexcept
    {
        auto *dm = getDeviceManager();
        if (dm == nullptr)
            return 0.0;
        auto *dev = dm->getCurrentAudioDevice();
        if (dev == nullptr)
            return 0.0;
        const double sr = dev->getCurrentSampleRate();
        if (sr <= 0.0)
            return 0.0;
        const double totalSamples = static_cast<double>(dev->getCurrentBufferSizeSamples())
                                  + static_cast<double>(dev->getOutputLatencyInSamples())
                                  + static_cast<double>(dev->getInputLatencyInSamples());
        return (totalSamples * 1000.0) / sr;
    }

    bool openAsioControlPanel() const
    {
        auto *dm = getDeviceManager();
        if (dm == nullptr)
            return false;
        auto *dev = dm->getCurrentAudioDevice();
        if (dev == nullptr || !dev->hasControlPanel())
            return false;
        return dev->showControlPanel();
    }

    bool hasAsioControlPanel() const noexcept
    {
        auto *dm = getDeviceManager();
        if (dm == nullptr)
            return false;
        auto *dev = dm->getCurrentAudioDevice();
        return dev != nullptr && dev->hasControlPanel();
    }

    void triggerTestOutput()
    {
        if (auto *dm = getDeviceManager())
            dm->playTestSound();
    }

    // Optional standalone quick WAV recorder (captured from processor post-output via tapAudioBlock).
    bool startRecordingWav(const juce::File &destFile, double sampleRate, int numChannels = 2)
    {
        stopRecordingWav();
        if (sampleRate <= 0.0)
            return false;
        destFile.getParentDirectory().createDirectory();
        if (destFile.existsAsFile())
            destFile.deleteFile();
        std::unique_ptr<juce::OutputStream> stream(destFile.createOutputStream());
        if (stream == nullptr)
            return false;

        juce::WavAudioFormat wav;
        const auto opts = juce::AudioFormatWriterOptions()
                              .withSampleRate(sampleRate)
                              .withNumChannels(std::clamp(numChannels, 1, 2))
                              .withBitsPerSample(24);
        auto writer = wav.createWriterFor(stream, opts);
        if (writer == nullptr)
            return false;

        writerThread_.startThread(juce::Thread::Priority::background);
        auto threaded = std::make_unique<juce::AudioFormatWriter::ThreadedWriter>(writer.release(), writerThread_, 65536);
        {
            std::lock_guard<std::mutex> lock(recMutex_);
            activeWriter_ = std::move(threaded);
            lastRecordedFile_ = destFile;
        }
        recording_.store(true, std::memory_order_release);
        return true;
    }

    void stopRecordingWav()
    {
        recording_.store(false, std::memory_order_release);
        std::unique_ptr<juce::AudioFormatWriter::ThreadedWriter> old;
        {
            std::lock_guard<std::mutex> lock(recMutex_);
            old = std::move(activeWriter_);
        }
        old.reset();
        writerThread_.stopThread(2000);
    }

    bool isRecordingWav() const noexcept { return recording_.load(std::memory_order_acquire); }

    juce::File lastRecordedFile() const
    {
        std::lock_guard<std::mutex> lock(recMutex_);
        return lastRecordedFile_;
    }

    // Lock-free-guarded audio tap: only writes if standalone recording is enabled.
    void tapAudioBlock(const float *const *channels, int /*numChannels*/, int numSamples) noexcept
    {
        if (!recording_.load(std::memory_order_acquire) || channels == nullptr || numSamples <= 0)
            return;
        std::unique_lock<std::mutex> lock(recMutex_, std::try_to_lock);
        if (!lock.owns_lock() || activeWriter_ == nullptr)
            return;
        activeWriter_->write(channels, numSamples);
    }

    // Optional Standalone click metronome (audio-thread safe, zero allocation).
    void setMetronomeEnabled(bool enabled) noexcept { metroEnabled_.store(enabled, std::memory_order_relaxed); }
    bool isMetronomeEnabled() const noexcept { return metroEnabled_.load(std::memory_order_relaxed); }
    void setMetronomeBpm(double bpm) noexcept { metroBpm_.store(std::clamp(bpm, 30.0, 300.0), std::memory_order_relaxed); }
    double metronomeBpm() const noexcept { return metroBpm_.load(std::memory_order_relaxed); }

    void mixMetronomeIfEnabled(float *left, float *right, int numSamples, double sampleRate) noexcept
    {
        if (!metroEnabled_.load(std::memory_order_relaxed) || !isStandaloneRuntime())
            return;
        if (left == nullptr || numSamples <= 0 || sampleRate <= 0.0)
            return;
        if (right == nullptr)
            right = left;

        const double samplesPerBeat = sampleRate * 60.0 / metroBpm_.load(std::memory_order_relaxed);
        const double clickSamples = sampleRate * 0.018;
        for (int i = 0; i < numSamples; ++i) {
            if (metroSamplePos_ < clickSamples) {
                const bool downbeat = (metroBeatCount_ % 4) == 0;
                const double freq = downbeat ? 1500.0 : 1000.0;
                const double env = 1.0 - (metroSamplePos_ / clickSamples);
                const float click = static_cast<float>(0.18 * env * env
                                                       * std::sin(6.283185307179586 * freq * metroSamplePos_ / sampleRate));
                left[i] += click;
                if (right != left)
                    right[i] += click;
            }
            metroSamplePos_ += 1.0;
            if (metroSamplePos_ >= samplesPerBeat) {
                metroSamplePos_ -= samplesPerBeat;
                ++metroBeatCount_;
            }
        }
    }

private:
    StandaloneAudioBridge() = default;
    ~StandaloneAudioBridge() { stopRecordingWav(); }

    std::atomic<juce::AudioDeviceManager *> deviceManager_{nullptr};
    std::atomic<bool> recording_{false};
    mutable std::mutex recMutex_;
    juce::TimeSliceThread writerThread_{"OpenAM-WAV-Recorder"};
    std::unique_ptr<juce::AudioFormatWriter::ThreadedWriter> activeWriter_;
    juce::File lastRecordedFile_;

    std::atomic<bool> metroEnabled_{false};
    std::atomic<double> metroBpm_{120.0};
    double metroSamplePos_ = 0.0;
    int metroBeatCount_ = 0;
};

} // namespace suite
