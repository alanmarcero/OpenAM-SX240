#pragma once

#include "Cpu8051.h"
#include "Pit8253.h"
#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace sx240 {

// Hardware-level snapshot of the Slave CPU's analog voice-board interface.
// Fed directly to the component-level analog DSP engine every sample / block.
struct VoiceBoardState {
    // 10x 8253 PIT divisors:
    uint32_t upperPrescaler = 4; // 2 (4'), 4 (8'), 8 (16')
    uint32_t lowerPrescaler = 4;
    std::array<uint32_t, 8> dco1Div{}; // Voices 0..7 Mode 2 sawtooth reset divider
    std::array<uint32_t, 8> dco2Div{}; // Voices 0..7 Mode 3 square divider
    std::array<uint32_t, 8> dco1Seq{}; // Write sequence counter (detects DCO1 re-init)

    // 12 hardware switched-capacitor ADSR clock dividers:
    // [0]=Attack, [1]=Decay, [2]=Release
    std::array<uint32_t, 3> upperVcfEgDiv{ 10, 10, 10 };
    std::array<uint32_t, 3> upperVcaEgDiv{ 10, 10, 10 };
    std::array<uint32_t, 3> lowerVcfEgDiv{ 10, 10, 10 };
    std::array<uint32_t, 3> lowerVcaEgDiv{ 10, 10, 10 };

    // 48x 10-bit Sample-and-Hold DAC channels (0..1023) latched via 6x CD4051 (0x2000..0x202F)
    std::array<uint16_t, 48> shDac{};

    // Hardware digital control latches
    uint8_t latch2030 = 0; // bit 7: Upper Ensem, bit 6: Lower Ensem, bits 5..4: I21 555 buzzer pitch/enable, bit 0: INH mute strobe (active low)
    uint8_t latch2038 = 0; // bit 0: DCO2 GrpA(0..3), bit 1: DCO2 GrpB(4..5), bit 2: DCO2 GrpC(6..7), bit 3: GrpB is Lower
    uint8_t gateLatch = 0; // 0x3000: bit v = Voice v Gate HIGH
    uint32_t inhStrobeCount = 0; // Increments on every falling edge (1 -> 0) of latch2030 bit 0
};

// Hardware-level front panel display & LED state driven directly by Master 8031 ports 0x2400..0x2707.
struct PanelHardwareState {
    // 8-character 16-segment VFD display (col 7 = leftmost, col 0 = rightmost!)
    std::array<uint8_t, 8> vfdHi{};     // 0x2700..0x2707 (segments a2,a1,k,j,b,h,g2,f)
    std::array<uint8_t, 8> vfdLo{};     // 0x2600..0x2607 (segments d2,m,d1,l,n,c,e,g1)
    std::array<uint8_t, 8> panelLeds{}; // 0x2400..0x2407
    std::array<uint8_t, 8> paramLeds{}; // 0x2500..0x2507 (42 parameter matrix LEDs across [0..5])
};

// Complete SX-240 Dual-8031 Digital Board Emulator.
class Sx240Board {
public:
    static constexpr double kCpuClockHz = 12000000.0;
    static constexpr double kMachineCyclesPerSec = 1000000.0; // 12 MHz / 12 = 1.0 MHz (1 us/cycle)
    static constexpr int kMasterInt0PeriodUs = 1000;          // 1.0 kHz display/encoder scan tick
    static constexpr size_t kPatchBytes = 70;
    static constexpr size_t kPatchFrameBytes = 146;           // F0 40 7E 06 <slot> <140 nibbles> F7
    static constexpr int kNumPatches = 48;

    Sx240Board();

    // Load Master (16 KB) and Slave (8 KB) EPROM binaries
    bool loadRoms(const uint8_t* masterRom, size_t masterSize,
                  const uint8_t* slaveRom, size_t slaveSize);
    bool loadRomFiles(const std::string& masterPath, const std::string& slavePath);

    // Load SX-240 / Tauntek SysEx (.syx) directly into Master 8 KB battery-backed NVRAM
    // (supports 0x06 patch dumps, 0x07 sequence dumps, 0x08 sequence extra data).
    // Returns number of decoded SysEx blocks applied.
    int loadSysexToNvram(const uint8_t* data, size_t size);
    bool loadSysexFileToNvram(const std::string& path);

    // Export all 48 patches from Master NVRAM as standard Tauntek SysEx (7008 bytes)
    std::vector<uint8_t> exportPatchesSysex() const;

    // Power-on reset. If coldReset==true, asserts P1.2 high during boot (clears NVRAM & displays RESET).
    // If coldReset==false (default), preserves battery-backed NVRAM and boots immediately into active patch.
    void reset(bool coldReset = false);

    // Advance both Master and Slave 8031 CPUs in lockstep by `microseconds` (1 us = 1 machine cycle).
    void stepMicroseconds(int microseconds);

    // MIDI IN -> Master RXD (31,250 bps)
    void sendMidiByte(uint8_t byte);
    void sendMidiMessage(const uint8_t* data, size_t len);

    // MIDI OUT <- Slave TXD callback (includes Tauntek SysEx dumps!)
    void setMidiOutCallback(std::function<void(uint8_t)> cb) { onMidiOut_ = std::move(cb); }

    // Active MIDI channel & Omni state (Master IRAM 0x4D & 0x24.6; identical in Stock & Tauntek).
    uint8_t activeMidiChannel() const noexcept { return uint8_t(master_.iram(0x4D) & 0x0F); }
    bool isOmniOff() const noexcept { return (master_.iram(0x24) & 0x40) != 0; }

    // Clear both Upper (0x0F28..0x0F2F) and Lower/seq (0x0F20..0x0F27) MIDI key bitmaps,
    // and optionally zero gateLatch_ immediately (true on Panic / CC 120 / reset / loadSnapshot).
    void clearMidiHeldNotes(bool clearGateLatch = false) noexcept;

    // Front Panel Switch Matrix (row 0..5 -> 0x2100..0x2105, bit 0..7)
    void setPanelButton(int row, int bit, bool pressed);
    void pressPanelButtonBriefly(int row, int bit, int holdMs = 75);

    // Memory Protect switch (0x2105.7: true = Release/Write-Enabled, false = Protected)
    void setMemoryProtectRelease(bool writeEnabled);
    bool isMemoryProtectReleased() const { return memProtectRelease_; }

    // Release/Footswitch pedal (Master P1.6: false = Normal Release, true = Short Release Clamp)
    void setReleaseCancelPedal(bool active) { releaseCancelPedal_ = active; }

    // 61-key Keyboard Matrix (key 0..60 = MIDI 36 C2 .. MIDI 96 C7 -> 0x2108..0x210F)
    void setKeyState(int keyIndex, bool down);
    void releaseAllKeys();

    // Quadrature Data Wheel (positive = clockwise / increment, negative = counter-clockwise / decrement)
    void queueWheelDelta(int steps);

    // Analog Pitch Bender lever (-1.0 .. +1.0, center = 0.0 -> SAR ADC reads 0x80)
    void setPitchBendLever(float normalized);
    float pitchBendLever() const { return pitchBendLever_; }

    // External Sequencer Clock (Master P3.3 INT1, polled in 1 kHz INT0 ISR, dual-edge 24 PPQN)
    void pulseExtClock(int durationUs = 2000);

    // Read current hardware states
    VoiceBoardState getVoiceBoardState() const;
    const PanelHardwareState& panelState() const { return panel_; }

    // Direct NVRAM access for plugin state save/restore (8 KB)
    const std::array<uint8_t, 8192>& nvram() const { return nvram_; }
    void setNvram(const uint8_t* data, size_t size);
    void copyUpperToLower();
    void copyLowerToUpper();
    void swapUpperLower();

    // Active 70-byte Upper (0x0000..0x0045) & Lower (0x0080..0x00C5) NVRAM buffers + mode byte (0x0046).
    void getActivePatchBuffers(uint8_t upper70[70], uint8_t lower70[70], uint8_t& modeByte) const noexcept;
    void setActivePatchBuffers(const uint8_t* upper70, const uint8_t* lower70,
                               uint8_t modeByte, bool applyMode) noexcept;

    // Full machine snapshot (dual 8031 CPUs, NVRAM, Slave RAM, 10x 8253 PITs, 48x S&H DACs,
    // control latches, and VFD/LED panel state) so unsaved edits & active patch survive restarts.
    struct MachineSnapshot {
        Cpu8051::State master{};
        Cpu8051::State slave{};
        std::array<uint8_t, 8192> nvram{};
        std::array<uint8_t, 2048> slaveRam{};
        std::array<std::array<Pit8253::Channel, 3>, 10> pits{};
        std::array<uint16_t, 48> shDac{};
        uint8_t latch2030 = 0;
        uint8_t latch2038 = 0;
        uint8_t memProtectRelease = 1;
        float pitchBendLever = 0.0f;
        uint8_t pitchBendTarget8 = 0x80;
        int32_t int0AccumUs = 0;
        PanelHardwareState panel{};
        std::array<uint8_t, 8> stage24{}, stage25{}, stage26{}, stage27{};
        uint8_t lastDispHighByte = 0;
    };

    MachineSnapshot saveSnapshot() const;
    void loadSnapshot(const MachineSnapshot& snap);

    // Load ROMs and immediately apply a MachineSnapshot without running the 2.1 s boot fast-forward.
    bool loadRomsWithSnapshot(const uint8_t* masterRom, size_t masterSize,
                              const uint8_t* slaveRom, size_t slaveSize,
                              const MachineSnapshot& snap);

    // Helper: decode current 8-character VFD display to human-readable ASCII string (left-to-right!)
    std::string decodeVfdAscii() const;
    void decodeVfdAsciiFixed(char* dst, size_t dstSize) const noexcept;

    // Helper: decode active parameter index (0..41) from Master's 0x2500..0x2505 LEDs, or -1 if none
    int activeParamMatrixIndex() const;

    // Helper: read patch name (0..47) directly from NVRAM
    std::string readNvramPatchName(int program0to47) const;

    // Lock-free-friendly zero-allocation patch-name reader + revision counter.
    void readAllPatchNames(std::array<std::array<char, 9>, 48>& out) const noexcept;
    uint32_t patchNamesRevision() const noexcept { return patchNamesRev_; }

    // Inspection
    bool isReady() const { return master_.hasRom() && slave_.hasRom(); }
    bool hasPendingUart() const noexcept { return master_.uartBusy() || slave_.uartBusy(); }
    uint8_t gateLatch() const noexcept { return gateLatch_; }
    const Cpu8051& masterCpu() const { return master_; }
    const Cpu8051& slaveCpu() const { return slave_; }
    uint8_t slaveRam(uint16_t addr) const { return slaveRam_[addr & 0x7FF]; }

    // Utility: load a 16KB or 32KB (0x4000 offset 27C256) EPROM file cleanly
    static bool readEpromFile(const std::string& path, size_t expectedSize, std::vector<uint8_t>& out);

    // Patch SysEx / NVRAM helpers shared with the plugin and tests
    static uint8_t computePatchChecksum(const uint8_t patch70[kPatchBytes]) noexcept;
    static bool unpackPatchSysexFrame(const uint8_t* frame146, size_t size,
                                      uint8_t outPatch70[kPatchBytes],
                                      uint8_t* outSlot = nullptr) noexcept;
    static std::string decodePatchName(const uint8_t patch70[kPatchBytes]);

private:
    Cpu8051 master_;
    Cpu8051 slave_;

    // Master 8 KB battery-backed SRAM (0x0000..0x1FFF)
    std::array<uint8_t, 8192> nvram_{};

    // Slave 2 KB SRAM (0x0000..0x07FF)
    std::array<uint8_t, 2048> slaveRam_{};

    // 10x Intel 8253 PITs at Slave 0x1000..0x1027
    std::array<Pit8253, 10> pits_{};

    // 48x 10-bit Sample-and-Hold DAC channels (Slave 0x2000..0x202F)
    std::array<uint16_t, 48> shDac_{};
    uint8_t latch2030_ = 0;
    uint8_t latch2038_ = 0;
    uint8_t gateLatch_ = 0;
    uint32_t inhStrobeCount_ = 0;

    // Input matrices (active HIGH)
    std::array<uint8_t, 6> panelSwitches_{};
    std::array<uint8_t, 8> keyMatrix_{};
    bool memProtectRelease_ = true;
    bool coldResetPin_ = false;
    bool releaseCancelPedal_ = false;

    // Timed momentary button presses (row, bit, remainingUs)
    struct TimedPress {
        int row = 0;
        int bit = 0;
        int remainingUs = 0;
    };
    std::array<TimedPress, 32> timedPresses_{};
    size_t timedPressCount_ = 0;

    // Quadrature Data Wheel generator (Master T1=P3.5, T0=P3.4)
    int wheelQueue_ = 0; // positive=CW, negative=CCW
    int wheelPhase_ = 0; // 0=idle(T1=0), 1=T1 high before falling edge
    bool wheelT1_ = false;
    bool wheelT0_ = false;

    // External clock pulse on Master P3.3 (INT1)
    int extClkPulseUs_ = 0;

    // Analog Pitch Bender (SAR ADC target 0..255, center = 128)
    float pitchBendLever_ = 0.0f;
    uint8_t pitchBendTarget8_ = 0x80;

    // Master INT0 scan clock divider
    int int0AccumUs_ = 0;
    int masterCycleDebt_ = 0;
    int slaveCycleDebt_ = 0;

    // Master display/LED de-glitching latches
    PanelHardwareState panel_{};
    std::array<uint8_t, 8> stage24_{}, stage25_{}, stage26_{}, stage27_{};
    uint8_t lastDispHighByte_ = 0;
    uint32_t patchNamesRev_ = 1;

    std::function<void(uint8_t)> onMidiOut_;

    void wireBuses();
    void initDefaultNvram();
    void syncActiveBuffersToSlave(bool upper, bool lower) noexcept;
    void tickWheelOnInt0();
};

} // namespace sx240
