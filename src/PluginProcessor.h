#pragma once

#include "dsp/AnalogEngine.h"
#include "emu/Sx240Board.h"
#include "suite/AbSlots.h"
#include "suite/AnalogUnisonStrip.h"
#include "suite/ExtendedSettings.h"
#include "suite/ExtendedSettingsDialog.h"
#include "suite/LastSessionState.h"
#include "suite/LockFreeQueue.h"
#include "suite/MidiCcMapping.h"
#include "suite/MidiOutFramer.h"
#include "suite/ParameterUndo.h"
#include "suite/PatchBankManager.h"
#include "suite/SafetyLimiter.h"
#include "suite/StandaloneAudioBridge.h"
#include <juce_audio_processors/juce_audio_processors.h>
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

class OpenAmSx240Processor : public juce::AudioProcessor,
                             private juce::AudioProcessorValueTreeState::Listener,
                             private juce::Timer {
public:
    static constexpr int kBoardCount = 3;
    static constexpr int kVoicesPerBoard = 8;
    static constexpr int kTotalVoices = kBoardCount * kVoicesPerBoard;

    enum class FirmwareVariant { Tauntek = 0, Stock = 1 };

    struct UiSnapshot {
        sx240::PanelHardwareState panel{};
        std::string vfdAscii = "NO ROM  ";
        int activeParamIdx = -1;
        uint32_t activeVoices = 0;
        uint8_t lowerVoiceMask = 0;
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
        float lowerVolume = 0.35f;
        float peakL = 0.0f;
        float peakR = 0.0f;
        float limiterGrDb = 0.0f;
        bool clipped = false;
        float cpuLoadPct = 0.0f;
        int currentProgram = 0;
        std::array<bool, 61> keysDown{};
        std::string statusText;
    };

    OpenAmSx240Processor();
    ~OpenAmSx240Processor() override;

    // juce::AudioProcessor
    void prepareToPlay(double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void reset() override;
    bool isBusesLayoutSupported(const BusesLayout& layouts) const override;
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    void processBlockBypassed(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiMessages) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return "OpenAM-SX240"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return true; }
    bool isMidiEffect() const override { return false; }
    // VCA Release 99 to -60 dB: ln(1000) x 65536 x 0.3425 ms x 1.06 max drift = 164.4 s, plus under 0.05 s of delays.
    double getTailLengthSeconds() const override { return 165.0; }

    int getNumPrograms() override { return 48; }
    int getCurrentProgram() override { return currentProgram_.load(std::memory_order_relaxed); }
    void setCurrentProgram(int index) override;
    const juce::String getProgramName(int index) override;
    void changeProgramName(int, const juce::String&) override {}

    void getStateInformation(juce::MemoryBlock& destData) override;
    void setStateInformation(const void* data, int sizeInBytes) override;

    // Hardware UI Actions (lock-free FIFO -> audio thread; safe to call from GUI thread)
    void uiSetPanelButton(int row, int bit, bool pressed);
    void uiPressPanelButton(int row, int bit, int holdMs = 75);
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
    void allNotesOff();
    void copyUpperToLower();
    void copyLowerToUpper();
    void swapUpperLower();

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
    size_t pendingCcQueueSizeForTesting() const;
    bool isBoardAwakeForTesting(int boardIndex) const;
    int noteBoardOwnerForTesting(int ch0to15, int note0to127) const;

    // Suite integration API
    MidiCcMapping& midiCc() { return midiCc_; }
    const MidiCcMapping& midiCc() const { return midiCc_; }
    suite::PatchBankManager& patchManager() { return patchManager_; }
    const suite::ExtendedSettings& getExtendedSettings() const { return extSettings_; }
    void applyExtendedSettings(const suite::ExtendedSettings& next);
    const suite::MtsEspClient& mtsClient() const { return mtsClient_; }
    suite::HardwareRomInfo buildHardwareRomInfo() const;

    void rebuildPatchManagerBanks();
    bool loadPatchRecord(const suite::PatchRecord& rec);
    bool saveCurrentPatchToUserBank(const juce::String& name, const juce::String& bankId, const juce::String& category = {});
    bool revertToSavedPatch();
    void initPatch();
    void mutateCurrentPatch(float amount01);
    void copyPatchToClipboard();
    bool pastePatchFromClipboard();
    bool importPatchFile(const juce::File& file);
    bool exportPatchPackZip(const juce::File& dst);
    bool exportNvramBackup(const juce::File& dst) const;
    bool importNvramBackup(const juce::File& src);

    bool createUserPatchBank(const juce::String& name);
    bool renameUserPatchBank(const juce::String& bankId, const juce::String& newName);
    bool duplicateUserPatchBank(const juce::String& bankId);
    bool deleteUserPatchBank(const juce::String& bankId);

    void pushUndoSnapshot(const juce::String& label = "edit") { undo_.pushSnapshot(capturePatchStateBlock(), label); }
    bool performUndo();
    bool performRedo();
    bool canUndo() const { return undo_.canUndo(); }
    bool canRedo() const { return undo_.canRedo(); }
    void selectAbSlot(int slot);
    void copyActiveAbSlot();
    int abActiveSlot() const noexcept { return abSlots_.activeSlot(); }
    bool isPatchDirty() const noexcept { return patchDirty_.load(std::memory_order_relaxed); }
    juce::File renderPreviewWav();

    int savedEditorWidth() const noexcept { return savedEditorW_.load(std::memory_order_relaxed); }
    int savedEditorHeight() const noexcept { return savedEditorH_.load(std::memory_order_relaxed); }
    void setSavedEditorSize(int w, int h) noexcept {
        savedEditorW_.store(w, std::memory_order_relaxed);
        savedEditorH_.store(h, std::memory_order_relaxed);
    }

private:
    enum class CmdType : uint8_t {
        PanelButton,
        PanelPress,
        WheelDelta,
        PitchBend,
        ModWheel,
        KeyState,
        MemProtect,
        HostClockSync,
        ParamCell,
        ProgramChange,
        QueuedCcMsg,
        Panic,
        CopyUpperToLower,
        CopyLowerToUpper,
        SwapUpperLower,
        Reboot
    };

    struct UiCmd {
        CmdType type = CmdType::Panic;
        int arg1 = 0;
        int arg2 = 0;
        int arg3 = 0;
        float farg = 0.0f;
    };

    struct UiSnapshotPod {
        sx240::PanelHardwareState panel{};
        char vfdAscii[16]{};
        int activeParamIdx = -1;
        uint32_t activeVoices = 0;
        uint8_t lowerVoiceMask = 0;
        std::array<float, 8> voiceEnvs{};
        std::array<float, 128> scopeL{};
        std::array<float, 128> scopeR{};
        bool romsLoaded = false;
        bool hasStockRom = false;
        bool memProtectRelease = true;
        bool hostClockSync = false;
        int firmware = 0;
        float pitchBendLever = 0.0f;
        float modWheel = 0.0f;
        float masterVolume = 0.85f;
        float lowerVolume = 0.35f;
        float peakL = 0.0f;
        float peakR = 0.0f;
        float limiterGrDb = 0.0f;
        bool clipped = false;
        float cpuLoadPct = 0.0f;
        int currentProgram = 0;
        std::array<bool, 61> keysDown{};
        char statusText[128]{};
    };

    struct PatchNamesPod {
        std::array<std::array<char, 9>, 48> names{};
    };

    struct ActivePatchPod {
        std::array<uint8_t, 70> upper{};
        std::array<uint8_t, 70> lower{};
        uint8_t modeByte = 0;
        bool valid = false;
        bool ccIdle = true;
    };

    struct DeferredMidiMsg {
        std::array<uint8_t, 3> data{};
        uint8_t size = 0;
    };

    struct QueuedCc { uint8_t status = 0xB0; uint8_t cc = 0; uint8_t val = 0; };
    struct ButtonStep { int row = 0; int bit = 0; int holdUs = 0; int gapUs = 0; };
    struct MirroredSoundState {
        std::array<uint8_t, 70> upper{};
        std::array<uint8_t, 70> lower{};
        uint8_t modeByte = 0;
        uint8_t masterTune = 49;
        uint8_t panelLeds1 = 0;
        uint8_t panelLeds2 = 0;
        uint8_t midiChannel = 0;
        bool omniOff = false;
        bool valid = false;
    };

    static juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout();
    void parameterChanged(const juce::String& parameterID, float newValue) override;
    void timerCallback() override;
    bool pushUiCmd(const UiCmd& cmd);
    void enqueuePacedCcLocked(uint8_t cc, uint8_t value, uint8_t channel = 0);
    void clearCcQueueLocked() noexcept;
    void pushButtonStepLocked(const ButtonStep& step);
    void clearButtonSeqLocked() noexcept { btnSeqHead_ = btnSeqTail_ = btnSeqCount_ = 0; }
    void releaseButtonSeqLocked();
    void queueProgramSelectStepsLocked(int prog0to47);
    void clearKeyTrackingLocked() noexcept;
    void releaseMappedKeyLocked(int mappedNote) noexcept;
    void performAllNotesOffLocked(bool silenceAudio, bool restoreRelease, bool clearBtnSeq);
    void refreshLastRtParamsLocked();
    void deferMidiBuffer(const juce::MidiBuffer& midiMessages) noexcept;
    void drainDeferredMidiLocked(const suite::RtSettings& rt);
    void applyModWheelLocked(float val);
    void drainUiCommandsLocked();
    void syncChangedApvtsRtLocked();
    void pumpDeferredActionsLocked(int stepUs, bool turboMidi);
    void handleMidiMessageLocked(const juce::MidiMessage& msg, const suite::RtSettings& rt);
    void emitOutgoingMidi(juce::MidiBuffer& midiMessages);
    void syncExtraBoardsFromPrimaryLocked(bool reloadRoms);
    void sendMidiToAwakeExtraBoardsLocked(const uint8_t* data, size_t len, bool markAsleepDirty = true);
    int chooseBoardForNoteLocked(int ch, int note);
    void wakeExtraBoardLocked(int boardIdx);
    void sendNoteOffToOwnerLocked(int ch, int note, uint8_t statusByte, uint8_t relVel);
    void syncLiveBoard0EditsLocked();
    void updateExtraBoardSleepLocked(int numSamples);
    void publishUiSnapshotLocked();
    bool loadSinglePatchFromSysexBank(const uint8_t* data, size_t size, int slotIndex);
    juce::MemoryBlock capturePatchStateBlock();
    void applyPatchStateBlock(const juce::MemoryBlock& mb, bool preserveLocked = false);
    void updateLatencyOnMessageThread();
    void resetAuxDelayLocked() noexcept;

    mutable std::mutex boardMutex_;
    sx240::Sx240Board board_;
    sx240::AnalogEngine analog_;
    std::array<std::unique_ptr<sx240::Sx240Board>, kBoardCount - 1> extraBoards_;
    std::array<std::unique_ptr<sx240::AnalogEngine>, kBoardCount - 1> extraAnalogs_;
    std::array<sx240::Sx240Board*, kBoardCount> boards_{};
    std::array<sx240::AnalogEngine*, kBoardCount> analogs_{};
    std::unique_ptr<sx240::Sx240Board::MachineSnapshot> scratchSnap_;

    std::vector<uint8_t> tauntekMasterRom_;
    std::vector<uint8_t> stockMasterRom_;
    std::vector<uint8_t> slaveRom_;
    std::vector<uint8_t> factorySyxBytes_;
    std::string tauntekRomPath_;
    std::string stockRomPath_;
    std::string slaveRomPath_;
    std::string factorySyxName_;
    std::string romSha256_;
    std::string romCrc32_;
    FirmwareVariant activeFirmware_ = FirmwareVariant::Tauntek;
    std::string statusText_ = "Searching for SX-240 ROMs...";

    double sampleRate_ = 48000.0;
    double usAccum_ = 0.0;
    bool bypassReleased_ = false;

    // Pre-allocated RT-safe ring queues (zero heap allocation on audio thread!)
    static constexpr size_t kCcCap = 128;
    std::array<QueuedCc, kCcCap> ccRing_{};
    size_t ccHead_ = 0, ccTail_ = 0, ccCount_ = 0;
    int ccCooldownUs_ = 0;

    static constexpr size_t kBtnCap = 64;
    std::array<ButtonStep, kBtnCap> btnSeqRing_{};
    size_t btnSeqHead_ = 0, btnSeqTail_ = 0, btnSeqCount_ = 0;
    int seqWaitUs_ = 0;
    bool seqHolding_ = false;
    bool seqMirrorExtra_ = false;
    int seqCurRow_ = -1, seqCurBit_ = -1;

    static constexpr size_t kDeferredMidiCap = 512;
    static constexpr size_t kDeferredSysexCap = 16384;
    std::array<DeferredMidiMsg, kDeferredMidiCap> deferredMidi_{};
    size_t deferredMidiHead_ = 0, deferredMidiTail_ = 0, deferredMidiCount_ = 0;
    std::array<uint8_t, kDeferredSysexCap> deferredSysex_{};
    size_t deferredSysexLen_ = 0;

    std::mutex uiCmdPushMutex_;
    suite::SpscRing<UiCmd, 256> uiCmdFifo_;
    suite::SpscRing<uint8_t, 4096> midiOutByteFifo_;
    suite::MidiOutFramer<> midiOutFramer_;
    mutable suite::TripleBuffer<UiSnapshotPod> snapPodBuf_;
    mutable suite::TripleBuffer<PatchNamesPod> patchNamesBuf_;
    mutable std::mutex patchNamesReadMutex_;
    uint32_t lastPublishedNamesRev_ = 0;
    mutable suite::TripleBuffer<ActivePatchPod> activePatchBuf_;
    mutable std::mutex activePatchReadMutex_;

    bool hostClockSync_ = false;
    double lastPpq_ = -1.0;
    float modWheel_ = 0.0f;
    bool modWheelEngagedLfo_ = false;

    std::array<bool, 61> uiKeys_{};
    std::array<bool, 61> midiKeys_{};
    std::array<int8_t, 16 * 128> activeMappedNote_{};
    std::array<int8_t, 16 * 128> noteBoardOwner_{};
    std::array<uint8_t, 16 * 128> noteRefCount_{};
    std::array<uint8_t, 61> midiKeyCount_{};
    std::array<int, kBoardCount> boardHeldCount_{};
    std::array<bool, kBoardCount> boardAwake_{ true, false, false };
    std::array<bool, kBoardCount> boardSyncDirty_{ false, false, false };
    std::array<int, kBoardCount> boardKeepAwakeSamples_{};
    std::array<int, kBoardCount> boardTailSamples_{};
    std::array<float, kBoardCount> boardBlockPeak_{};
    std::array<int, 16> channelRrCursor_{};
    std::array<uint8_t, 16> lastCc64_{};
    std::array<uint16_t, 16> lastMidiPitchBend_{};
    MirroredSoundState mirroredSound_{};
    std::array<float, 128> scopeL_{};
    std::array<float, 128> scopeR_{};
    int scopePos_ = 0;
    int scopeDecim_ = 0;
    float lastPeakL_ = 0.0f;
    float lastPeakR_ = 0.0f;
    float lastCpuPct_ = 0.0f;

    std::array<std::atomic<float>, 28> lastRtParams_{};
    std::array<const MidiCcMapping::Entry*, 28> ccRtEntries_{};
    std::array<const MidiCcMapping::Entry*, 7> unisonCcEntries_{};
    uint64_t lastUndoHash_ = 0;
    int lastObservedHwProg_ = -1;
    std::array<uint8_t, 70> lastSyncedUpper_{};
    bool hasSyncedUpper_ = false;

    std::atomic<int> currentProgram_{ 0 };
    std::atomic<bool> restoringState_{ false };
    std::atomic<bool> patchDirty_{ false };
    std::atomic<int> savedEditorW_{ 0 };
    std::atomic<int> savedEditorH_{ 0 };

    juce::AudioProcessorValueTreeState apvts_;
    MidiCcMapping midiCc_;
    suite::AnalogUnisonEnsemble unisonEnsemble_;
    suite::SafetyLimiter safetyLimiter_;
    std::array<float, suite::SafetyLimiter::kRingSize> upperDelayRing_{};
    std::array<float, suite::SafetyLimiter::kRingSize> lowerDelayRing_{};
    int auxDelayPos_ = 0;
    bool auxDelayWasLookahead_ = false;
    suite::ExtendedSettings extSettings_;
    suite::TripleBuffer<suite::RtSettings> rtSettingsBuf_;
    suite::MtsEspClient mtsClient_;
    suite::PatchBankManager patchManager_;
    juce::File userBanksRoot_;
    suite::StateUndoManager undo_;
    suite::AbCompareSlots abSlots_;
    juce::MemoryBlock lastSavedBlock_;
    juce::MemoryBlock clipboardBlock_;
    suite::LastSessionState lastSession_{ *this, "OpenAM-SX240" };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(OpenAmSx240Processor)
};
