#pragma once

#include "dsp/AnalogEngine.h"
#include "emu/Sx240Board.h"
#include "suite/LastSessionState.h"
#include <juce_audio_processors/juce_audio_processors.h>
#include <array>
#include <atomic>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

class OpenAmSx240Processor : public juce::AudioProcessor,
                             private juce::AudioProcessorValueTreeState::Listener {
public:
    enum class FirmwareVariant { Tauntek = 0, Stock = 1 };

    struct UiSnapshot {
        sx240::PanelHardwareState panel{};
        std::string vfdAscii = "NO ROM  ";
        int activeParamIdx = -1;
        uint8_t activeVoices = 0;
        std::array<float, 8> voiceEnvs{};
        std::array<float, 128> scopeL{};
        std::array<float, 128> scopeR{};
        bool romsLoaded = false;
        bool hasStockRom = false;
        bool memProtectRelease = true;
        bool hostClockSync = false;
        FirmwareVariant firmware = FirmwareVariant::Tauntek;
        float pitchBendLever = 0.0f;
        float modWheel = 0.0f;
        float masterVolume = 0.85f;
        float lowerVolume = 1.0f;
        std::array<bool, 61> keysDown{};
        std::string statusText;
    };

    OpenAmSx240Processor();
    ~OpenAmSx240Processor() override;

    // juce::AudioProcessor
    void prepareToPlay(double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    bool isBusesLayoutSupported(const BusesLayout& layouts) const override;
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return "OpenAM-SX240"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return true; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 4.0; }

    int getNumPrograms() override { return 48; }
    int getCurrentProgram() override { return currentProgram_.load(); }
    void setCurrentProgram(int index) override;
    const juce::String getProgramName(int index) override;
    void changeProgramName(int, const juce::String&) override {}

    void getStateInformation(juce::MemoryBlock& destData) override;
    void setStateInformation(const void* data, int sizeInBytes) override;

    // Hardware UI Actions (safe to call from GUI thread)
    void uiSetPanelButton(int row, int bit, bool pressed);
    void uiPressPanelButton(int row, int bit, int holdMs = 40);
    void uiQueueWheel(int steps);
    void uiSetPitchBendLever(float val);
    void uiSetModWheel(float val);
    void uiSetKey(int key0to60, bool down);
    void uiSetMemoryProtectRelease(bool writeEnabled);
    void uiSetHostClockSync(bool enabled);
    void uiSetMasterVolume(float vol);
    void uiSetLowerVolume(float vol);
    void uiSelectParamMatrixCell(int targetIdx0to41);
    void uiSelectProgram(int prog0to47);
    void uiSwitchFirmware(FirmwareVariant variant);
    void uiReboot(bool coldReset = false);

    // ROM & SysEx file management
    bool loadRomsFromFiles(const juce::File& masterFile, const juce::File& slaveFile,
                           bool isStockMaster = false);
    bool loadSysexFile(const juce::File& syxFile);
    bool savePatchesSysexFile(const juce::File& outFile);
    void autoDiscoverRomsAndPresets();

    UiSnapshot getUiSnapshot() const;
    std::vector<std::string> getAllPatchNames() const;
    juce::AudioProcessorValueTreeState& apvts() { return apvts_; }

    // Direct step helper for headless verification / snapshot tool
    void runIdleUiCycles(int milliseconds);
    void markSessionStateDirty() noexcept { lastSession_.markDirty(); }
    suite::LastSessionState& lastSessionForTesting() noexcept { return lastSession_; }

private:
    static juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout();
    void parameterChanged(const juce::String& parameterID, float newValue) override;
    void enqueuePacedCc(uint8_t cc, uint8_t value, uint8_t channel = 0);
    void applyModWheelLocked(float val);
    void pumpDeferredActions(int stepUs);

    mutable std::mutex boardMutex_;
    sx240::Sx240Board board_;
    sx240::AnalogEngine analog_;

    // Cached ROM images so switching Tauntek <-> Stock is instant
    std::vector<uint8_t> tauntekMasterRom_;
    std::vector<uint8_t> stockMasterRom_;
    std::vector<uint8_t> slaveRom_;
    FirmwareVariant activeFirmware_ = FirmwareVariant::Tauntek;
    std::string statusText_ = "Searching for SX-240 ROMs...";

    // Sample-to-microsecond accumulator for exact 12 MHz / 1 Mcycle lockstep
    double sampleRate_ = 48000.0;
    double usAccum_ = 0.0;

    // Paced MIDI CC queue (protects Tauntek's 1-slot CC mailbox during simultaneous DAW automation)
    struct QueuedCc { uint8_t status; uint8_t cc; uint8_t val; };
    std::deque<QueuedCc> ccQueue_;
    int ccCooldownUs_ = 0;

    // Automated button-step queue (for 1-click Parameter Matrix cell jump & Program selection)
    struct ButtonStep { int row; int bit; int holdUs; int gapUs; };
    std::deque<ButtonStep> buttonSeq_;
    int seqWaitUs_ = 0;
    bool seqHolding_ = false;
    int seqCurRow_ = -1, seqCurBit_ = -1;

    // MIDI output bytes collected from Slave TXD (thread-safe handoff to processBlock)
    std::vector<uint8_t> midiOutBytes_;

    // Host clock -> CLKI pulse state
    bool hostClockSync_ = false;
    double lastPpq_ = -1.0;
    float modWheel_ = 0.0f;
    bool modWheelEngagedLfo_ = false;

    // Key tracking (merge UI virtual keyboard + external MIDI display feedback)
    std::array<bool, 61> uiKeys_{};
    std::array<bool, 61> midiKeys_{};

    // Scope ring buffer
    std::array<float, 128> scopeL_{};
    std::array<float, 128> scopeR_{};
    int scopePos_ = 0;
    int scopeDecim_ = 0;

    std::atomic<int> currentProgram_{ 0 };
    std::atomic<bool> restoringState_{ false };
    juce::AudioProcessorValueTreeState apvts_;
    suite::LastSessionState lastSession_{ *this, "OpenAM-SX240" };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(OpenAmSx240Processor)
};
