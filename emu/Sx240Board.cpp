#include "Sx240Board.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>

namespace sx240 {

namespace {

// Exact 8253 channel mapping decoded from Slave ROM 0x0C61 (DCO1) and 0x0D85 (DCO2).
// Address offset from 0x1000: chip = off >> 2, channel = off & 3.
constexpr uint8_t kDco1PitOffset[8] = { 0x02, 0x05, 0x08, 0x0A, 0x0D, 0x10, 0x12, 0x15 };
constexpr uint8_t kDco2PitOffset[8] = { 0x04, 0x06, 0x09, 0x0C, 0x0E, 0x11, 0x14, 0x16 };

// 42-entry front panel parameter matrix codes from Master ROM 0x22FC.
constexpr uint8_t kParamMatrixCodes[42] = {
    // Row 0 (top, cols 0..20)
    0x86, 0x85, 0x81, 0x76, 0x75, 0x71, 0x66, 0x51, 0x61, 0x41, 0x56,
    0x31, 0x21, 0x11, 0x82, 0x72, 0x62, 0x52, 0x42, 0x32, 0x46,
    // Row 1 (bottom, cols 0..20)
    0x65, 0x55, 0x83, 0x45, 0x73, 0x63, 0x53, 0x36, 0x43, 0x33, 0x35,
    0x26, 0x23, 0x13, 0x84, 0x74, 0x16, 0x64, 0x54, 0x44, 0x34
};

// Master ROM 16-segment font table (0x0E15, codes 0x00..0x40) for ASCII decoding helper.
struct SegCharEntry {
    uint8_t hi;
    uint8_t lo;
    char ch;
};
constexpr SegCharEntry kKnownChars[] = {
    {0x00, 0x00, ' '},
    {0x19, 0x23, '0'}, {0x10, 0x20, '1'}, {0x51, 0x03, '2'}, {0x51, 0x21, '3'},
    {0x58, 0x20, '4'}, {0x49, 0x21, '5'}, {0x49, 0x23, '6'}, {0x19, 0x20, '7'},
    {0x59, 0x23, '8'}, {0x59, 0x21, '9'},
    {0x8A, 0x46, '0'}, {0x08, 0x02, '1'}, {0x0A, 0xC4, '2'}, {0x0A, 0x86, '3'},
    {0x88, 0x82, '4'}, {0x82, 0x86, '5'}, {0x82, 0xC6, '6'}, {0x8A, 0x02, '7'},
    {0x8A, 0xC6, '8'}, {0x8A, 0x86, '9'},
    {0xD3, 0xE0, 'A'}, {0x5B, 0x27, 'B'}, {0x83, 0x45, 'C'}, {0x1B, 0x27, 'D'},
    {0x83, 0xC5, 'E'}, {0x83, 0xC0, 'F'}, {0xC3, 0x65, 'G'}, {0xD0, 0xE0, 'H'},
    {0x0B, 0x07, 'I'}, {0x0B, 0x46, 'J'}, {0x84, 0xC8, 'K'}, {0x80, 0x45, 'L'},
    {0xB4, 0x60, 'M'}, {0xB0, 0x68, 'N'}, {0x93, 0x65, 'O'}, {0xD3, 0xC0, 'P'},
    {0x93, 0x6D, 'Q'}, {0xD3, 0xC8, 'R'}, {0xC3, 0xA5, 'S'}, {0x0B, 0x02, 'T'},
    {0x90, 0x65, 'U'}, {0x84, 0x50, 'V'}, {0x90, 0x78, 'W'}, {0x24, 0x18, 'X'},
    {0x24, 0x02, 'Y'}, {0x07, 0x15, 'Z'},
    {0x6C, 0x9A, '*'}, {0x48, 0x82, '+'}, {0x40, 0x80, '-'}, {0x04, 0x10, '/'},
    {0x40, 0x85, '='}, {0x53, 0x02, '?'}, {0x18, 0x00, '"'}, {0x00, 0x10, '.'},
    {0xCB, 0xA7, '$'}, {0xCE, 0xB3, '%'}, {0x0D, 0x37, '&'}, {0x04, 0x08, '<'}, {0x20, 0x10, '>'},
    {0xA0, 0x48, '('}, {0x14, 0x30, ')'}, {0x82, 0x44, '['}, {0x11, 0x21, ']'}
};

// Master ROM 0x2C85 blank sequencer header: " BLANK  " (reversed) + 0x80 end marker.
constexpr uint8_t kBlankSeqHeader[9] = { 0x40, 0x40, 0x14, 0x17, 0x0A, 0x15, 0x0B, 0x40, 0x80 };

char decodePatchCharCode(uint8_t c) noexcept {
    if (c <= 9) return char('0' + c);
    if (c >= 0x0A && c <= 0x23) return char('A' + (c - 0x0A));
    switch (c) {
        case 0x24: return '[';
        case 0x25: return ']';
        case 0x26: return '"';
        case 0x27: return '$';
        case 0x28: return '%';
        case 0x29: return '&';
        case 0x2A: return '<';
        case 0x2B: return '>';
        case 0x2C: return '*';
        case 0x2D: return '+';
        case 0x2E: return '-';
        case 0x2F: return '.';
        case 0x30: return '/';
        case 0x31: return '=';
        case 0x32: return '?';
        case 0x3D: return '(';
        case 0x3E: return ')';
        case 0x40:
        case 0x7E: return ' ';
        default: return ' ';
    }
}

} // namespace

Sx240Board::Sx240Board() {
    initDefaultNvram();
    wireBuses();
}

void Sx240Board::initDefaultNvram() {
    nvram_.fill(0);
    // Initialize all 48 patch slots (0x0100..0x0E1F, 70 bytes each) to a playable warm Poly-8 Saw patch
    // in case no factpres.syx is loaded yet.
    for (int p = 0; p < 48; ++p) {
        uint8_t* slot = &nvram_[0x0100 + p * 70];
        // Name (stored right-to-left in bytes 0..7): "INIT    " (0x40 = SX-240 VFD space)
        slot[0] = 0x40; slot[1] = 0x40; slot[2] = 0x40; slot[3] = 0x40;
        slot[4] = 0x1D; // T
        slot[5] = 0x12; // I
        slot[6] = 0x17; // N
        slot[7] = 0x12; // I
        slot[0x08] = 30;   // DCO Bender Amt
        slot[0x09] = 0;    // Porta Speed
        slot[0x0A] = 0;    // Auto Bend
        slot[0x0B] = 0;    // DCO LFO Amt
        slot[0x0C] = 50;   // PW/PWM
        slot[0x0D] = 0;    // LFO Delay
        slot[0x0E] = 60;   // LFO Speed
        slot[0x0F] = 0;    // Noise
        slot[0x10] = 60;   // VCF Cutoff
        slot[0x11] = 15;   // VCF Resonance
        slot[0x12] = 40;   // VCF KCV
        slot[0x13] = 0;    // VCF LFO
        slot[0x14] = 45;   // VCF EG Amt
        slot[0x15] = 75;   // VCA EG Amt
        slot[0x16] = 0;    // VCA LFO
        slot[0x17] = 0;    // HPF
        slot[0x18] = 5;    // VCF Attack
        slot[0x19] = 45;   // VCF Decay
        slot[0x1A] = 55;   // VCF Sustain
        slot[0x1B] = 40;   // VCF Release
        slot[0x1C] = 2;    // VCA Attack
        slot[0x1D] = 60;   // VCA Decay
        slot[0x1E] = 85;   // VCA Sustain
        slot[0x1F] = 40;   // VCA Release
        slot[0x21] = 0;    // VCF Bender
        slot[0x22] = 49;   // DCO2 Coarse (center = 49 = 0 semitones)
        slot[0x23] = 52;   // DCO2 Fine (center = 49, +3 detune)
        slot[0x3B] = 0x03; // Poly-8 (bit 0 always 1, bit 1 = POLY-8)
        slot[0x3C] = 0x54; // Pulse PW (bit 6), Saw ON (bit 4), 8' range (bit 2), LFO ON (bit 0 = 0)
        slot[0x3F] = 0x62; // DCO2 ON (bit 6), Ensemble ON (bit 5), LFO Tri (bit 1)
        slot[0x40] = 0x00; // Sub OFF, Brass OFF
        slot[69] = computePatchChecksum(slot);
    }
    // Copy patch 0 into active Upper (0x0000..0x0045) and Lower (0x0080..0x00C5) buffers
    std::memcpy(&nvram_[0x0000], &nvram_[0x0100], 70);
    std::memcpy(&nvram_[0x0080], &nvram_[0x0100], 70);
    // Master Tune default = 49 (0x31 = exact 0-cent A=440 center)
    nvram_[0x00E3] = 0x31;
    // Single mode, Split 2-6 default (matches Master ROM 0x0AE2 cold reset)
    nvram_[0x0046] = 0x01;
    // Sequencer defaults: 4-beat time signature, internal tempo 50 (0x00 selects EXT CLOCK)
    nvram_[0x0F60] = 0x01;
    nvram_[0x0F61] = 0x32;
    for (int s = 0; s < 8; ++s) {
        std::memcpy(&nvram_[0x1000 + s * 0x200], kBlankSeqHeader, sizeof(kBlankSeqHeader));
    }
    std::memcpy(&nvram_[0x0E28], kBlankSeqHeader, 8);
    nvram_[0x0E30] = 0x00;
    ++patchNamesRev_;
}

void Sx240Board::wireBuses() {
    // ======================== MASTER 8031 BUS ========================
    Cpu8051::Bus masterBus;
    masterBus.readXram = [this](uint16_t addr) -> uint8_t {
        if (addr < 0x2000) {
            return nvram_[addr];
        }
        if (addr >= 0x2100 && addr <= 0x210F) {
            uint8_t idx = uint8_t(addr & 0x0F);
            if (idx < 6) {
                uint8_t v = panelSwitches_[idx];
                // Merge timed momentary presses
                for (size_t i = 0; i < timedPressCount_; ++i) {
                    const auto& tp = timedPresses_[i];
                    if (tp.row == idx && tp.remainingUs > 0) {
                        v |= uint8_t(1u << tp.bit);
                    }
                }
                if (idx == 5) {
                    if (memProtectRelease_) v |= 0x80;
                    else v &= 0x7F;
                }
                return v;
            }
            if (idx >= 8) {
                return keyMatrix_[idx - 8];
            }
            return 0x00;
        }
        return 0xFF;
    };

    masterBus.writeXram = [this](uint16_t addr, uint8_t val) {
        if (addr < 0x2000) {
            if (addr >= 0x0100 && addr < 0x0E20 && nvram_[addr] != val) {
                ++patchNamesRev_;
            }
            nvram_[addr] = val;
            return;
        }
        uint8_t hi = uint8_t(addr >> 8);
        uint8_t col = uint8_t(addr & 0x07);
        // Display & LED ports: 0x2400..0x2707
        // Master INT0 blanks with order (27, 25, 24, 26), then writes active column in order (27, 26, 24, 25).
        if (hi == 0x27) {
            stage27_[col] = val;
            lastDispHighByte_ = 0x27;
        } else if (hi == 0x26) {
            stage26_[col] = val;
            lastDispHighByte_ = 0x26;
        } else if (hi == 0x24) {
            stage24_[col] = val;
            lastDispHighByte_ = 0x24;
        } else if (hi == 0x25) {
            stage25_[col] = val;
            if (lastDispHighByte_ == 0x24) {
                // Active column commit!
                panel_.vfdHi[col] = stage27_[col];
                panel_.vfdLo[col] = stage26_[col];
                panel_.panelLeds[col] = stage24_[col];
                panel_.paramLeds[col] = stage25_[col];
            }
            lastDispHighByte_ = 0x25;
        }
    };

    masterBus.readPortPin = [this](int port, uint8_t latch) -> uint8_t {
        if (port == 1) {
            uint8_t pins = latch;
            // P1.2: 0 = NVRAM valid (normal boot), 1 = cold reset
            if (coldResetPin_) pins |= 0x04;
            else pins &= ~0x04;
            // P1.6: Release cancel / footswitch
            if (releaseCancelPedal_) pins |= 0x40;
            else pins &= ~0x40;
            // P1.7: Tape input (idle high)
            pins |= 0x80;
            return pins;
        }
        if (port == 3) {
            uint8_t pins = latch;
            // P3.3 (INT1): External Sequencer Clock (active low pulse)
            if (extClkPulseUs_ > 0) pins &= ~0x08;
            else pins |= 0x08;
            // P3.4 (T0) & P3.5 (T1): Quadrature Data Wheel
            if (wheelT0_) pins |= 0x10; else pins &= ~0x10;
            if (wheelT1_) pins |= 0x20; else pins &= ~0x20;
            return pins;
        }
        return latch;
    };

    // Master TXD -> wired directly to Slave RXD at exact 31,250 bps!
    masterBus.onUartTx = [this](uint8_t byte) {
        slave_.deliverUartRxTimed(byte);
    };

    master_.setBus(masterBus);
    // Bypass std::function for side-effect-free NVRAM while preserving patch-name revision tracking on 0x0100..0x0E1F writes.
    master_.setFastXram(nvram_.data(), 0x0000u, static_cast<uint16_t>(nvram_.size()), 0x0100u, 0x0E20u);

    // ======================== SLAVE 8031 BUS ========================
    Cpu8051::Bus slaveBus;
    slaveBus.readXram = [this](uint16_t addr) -> uint8_t {
        if (addr < 0x0800) {
            return slaveRam_[addr];
        }
        return 0xFF;
    };

    slaveBus.writeXram = [this](uint16_t addr, uint8_t val) {
        if (addr < 0x0800) {
            slaveRam_[addr] = val;
            return;
        }
        // 10x Intel 8253 PITs at 0x1000..0x1027
        if (addr >= 0x1000 && addr < 0x1028) {
            uint8_t off = uint8_t(addr - 0x1000);
            pits_[off >> 2].write(off & 3, val);
            return;
        }
        // 48x S&H Analog Multiplexer DAC channels (0x2000..0x202F) + Control Latches (0x2030, 0x2038)
        if (addr >= 0x2000 && addr <= 0x203F) {
            uint8_t off = uint8_t(addr & 0x3F);
            if (off < 48) {
                // Sample current 10-bit DAC word from P1 (bits 0..7), P3.4/T0 (bit 8), P3.5/T1 (bit 9)
                uint8_t p1 = slave_.portLatch(1);
                uint8_t p3 = slave_.portLatch(3);
                uint16_t dac10 = uint16_t(p1)
                               | (uint16_t((p3 >> 4) & 1) << 8)
                               | (uint16_t((p3 >> 5) & 1) << 9);
                shDac_[off] = dac10;
            } else if (off == 0x30) {
                if ((latch2030_ & 0x01) != 0 && (val & 0x01) == 0) {
                    ++inhStrobeCount_;
                }
                latch2030_ = val;
            } else if (off == 0x38) {
                latch2038_ = val;
            }
            return;
        }
        // 8-bit Voice Gate Latch at 0x3000
        if (addr == 0x3000) {
            gateLatch_ = val;
            return;
        }
    };

    slaveBus.readPortPin = [this](int port, uint8_t latch) -> uint8_t {
        if (port == 3) {
            // Slave P3.2 (INT0) = SAR ADC Comparator output (exact match to 0x186F..0x18BD)
            uint8_t p1 = slave_.portLatch(1);
            uint8_t p3 = slave_.portLatch(3);
            uint8_t dac8 = uint8_t(((p3 & 0x20) << 2) | ((p3 & 0x10) << 2) | (p1 >> 2));
            uint8_t invDac8 = uint8_t(~dac8);
            bool compHigh = (pitchBendTarget8_ < invDac8);
            uint8_t pins = latch;
            if (compHigh) pins |= 0x04;
            else pins &= ~0x04;
            return pins;
        }
        return latch;
    };

    // Slave TXD -> MIDI OUT (including Tauntek SysEx dumps!)
    slaveBus.onUartTx = [this](uint8_t byte) {
        if (onMidiOut_) onMidiOut_(byte);
    };

    slave_.setBus(slaveBus);
    slave_.setFastXram(slaveRam_.data(), 0x0000u, static_cast<uint16_t>(slaveRam_.size()));
}

bool Sx240Board::readEpromFile(const std::string& path, size_t expectedSize, std::vector<uint8_t>& out) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return false;
    std::streamsize sz = f.tellg();
    if (sz <= 0) return false;
    f.seekg(0, std::ios::beg);
    std::vector<uint8_t> raw(static_cast<size_t>(sz));
    if (!f.read(reinterpret_cast<char*>(raw.data()), sz)) return false;

    if (raw.size() == expectedSize) {
        out = std::move(raw);
        return true;
    }
    // Support 27C256 (32 KB) images where code starts at 0x4000 (Tauntek EPROM format)
    if (raw.size() == 32768 && (expectedSize == 16384 || expectedSize == 8192)) {
        out.assign(raw.begin() + 0x4000, raw.begin() + 0x4000 + expectedSize);
        return true;
    }
    return false;
}

bool Sx240Board::loadRoms(const uint8_t* masterRom, size_t masterSize,
                          const uint8_t* slaveRom, size_t slaveSize) {
    if (!masterRom || !slaveRom || masterSize < 4096 || slaveSize < 4096) return false;
    master_.loadRom(masterRom, masterSize);
    slave_.loadRom(slaveRom, slaveSize);
    reset(false);
    return true;
}

bool Sx240Board::loadRomsWithSnapshot(const uint8_t* masterRom, size_t masterSize,
                                      const uint8_t* slaveRom, size_t slaveSize,
                                      const MachineSnapshot& snap) {
    if (!masterRom || !slaveRom || masterSize < 4096 || slaveSize < 4096) return false;
    master_.loadRom(masterRom, masterSize);
    slave_.loadRom(slaveRom, slaveSize);
    loadSnapshot(snap);
    return true;
}

bool Sx240Board::loadRomFiles(const std::string& masterPath, const std::string& slavePath) {
    std::vector<uint8_t> m, s;
    if (!readEpromFile(masterPath, 16384, m)) return false;
    if (!readEpromFile(slavePath, 8192, s)) return false;
    return loadRoms(m.data(), m.size(), s.data(), s.size());
}

int Sx240Board::loadSysexToNvram(const uint8_t* data, size_t size) {
    if (!data || size < 8) return 0;
    int blocksLoaded = 0;
    bool loadedPatch0 = false;
    size_t i = 0;
    while (i < size) {
        if (data[i] != 0xF0) { ++i; continue; }
        size_t end = i + 1;
        while (end < size && data[end] != 0xF7) ++end;
        if (end >= size) break;

        size_t len = end - i + 1;
        // SX-240 Tauntek SysEx header: F0 40 7E <type> <index> <nibbles...> F7
        if (len >= 7 && data[i + 1] == 0x40 && data[i + 2] == 0x7E) {
            uint8_t type = data[i + 3];
            uint8_t idx = data[i + 4];
            size_t nibBytes = (end - (i + 5));
            size_t payloadBytes = nibBytes / 2;

            auto unpack = [&](uint16_t dstAddr, size_t count) {
                for (size_t k = 0; k < count && (dstAddr + k) < nvram_.size(); ++k) {
                    uint8_t lo = data[i + 5 + k * 2] & 0x0F;
                    uint8_t hi = data[i + 5 + k * 2 + 1] & 0x0F;
                    nvram_[dstAddr + k] = uint8_t(lo | (hi << 4));
                }
            };

            if (type == 0x06 && idx < 48 && payloadBytes >= 70) {
                unpack(uint16_t(0x0100 + idx * 70), 70);
                if (idx == 0) loadedPatch0 = true;
                ++blocksLoaded;
            } else if (type == 0x07 && idx < 8 && payloadBytes >= 512) {
                unpack(uint16_t(0x1000 + idx * 512), 512);
                ++blocksLoaded;
            } else if (type == 0x08 && idx == 0x01 && payloadBytes >= 240) {
                unpack(0x0E20, 240);
                ++blocksLoaded;
            }
        }
        i = end + 1;
    }
    if (loadedPatch0) {
        // Refresh active Upper/Lower buffers only when Patch 0 was loaded
        std::memcpy(&nvram_[0x0000], &nvram_[0x0100], 70);
        std::memcpy(&nvram_[0x0080], &nvram_[0x0100], 70);
    }
    if (blocksLoaded > 0) {
        if (nvram_[0x00E3] > 99) nvram_[0x00E3] = 49;
        ++patchNamesRev_;
    }
    return blocksLoaded;
}

bool Sx240Board::loadSysexFileToNvram(const std::string& path) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return false;
    std::streamsize sz = f.tellg();
    if (sz <= 0) return false;
    f.seekg(0, std::ios::beg);
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    if (!f.read(reinterpret_cast<char*>(buf.data()), sz)) return false;
    return loadSysexToNvram(buf.data(), buf.size()) > 0;
}

std::vector<uint8_t> Sx240Board::exportPatchesSysex() const {
    std::vector<uint8_t> out;
    out.reserve(48 * 146);
    for (int p = 0; p < 48; ++p) {
        out.push_back(0xF0);
        out.push_back(0x40);
        out.push_back(0x7E);
        out.push_back(0x06);
        out.push_back(uint8_t(p));
        const uint8_t* slot = &nvram_[0x0100 + p * 70];
        for (int k = 0; k < 70; ++k) {
            out.push_back(slot[k] & 0x0F);
            out.push_back((slot[k] >> 4) & 0x0F);
        }
        out.push_back(0xF7);
    }
    return out;
}

void Sx240Board::reset(bool coldReset) {
    slaveRam_.fill(0);
    for (auto& pit : pits_) pit.reset();
    shDac_.fill(0);
    latch2030_ = 0;
    latch2038_ = 0;
    gateLatch_ = 0;
    inhStrobeCount_ = 0;
    panel_ = PanelHardwareState{};
    stage24_.fill(0); stage25_.fill(0); stage26_.fill(0); stage27_.fill(0);
    lastDispHighByte_ = 0;
    int0AccumUs_ = 0;
    masterCycleDebt_ = 0;
    slaveCycleDebt_ = 0;
    wheelQueue_ = 0;
    wheelPhase_ = 0;
    wheelT0_ = false;
    wheelT1_ = false;
    extClkPulseUs_ = 0;
    timedPressCount_ = 0;
    coldResetPin_ = coldReset;

    master_.reset();
    slave_.reset();

    // Ensure P1.2 is only high briefly if coldReset requested, then release after boot check.
    if (isReady()) {
        // Run Slave first for ~5 ms so it finishes init before Master sends initial program dump
        for (int i = 0; i < 5000; i += 20) {
            slave_.runCycles(20);
        }
        // Step past initial boot check (10 ms), then release coldResetPin_
        stepMicroseconds(10000);
        coldResetPin_ = false;
        // Fast-forward past Tauntek's ~1.88 s MIDI channel splash (or ~3.83 s RESET + splash on cold boot)
        stepMicroseconds(coldReset ? 4200000 : 2100000);
        // Boot fast-forward is complete; discard any power-on INH strobe from the skipped boot window
        inhStrobeCount_ = 0;
    }
}

void Sx240Board::tickWheelOnInt0() {
    // Master INT0 ISR checks falling edge of T1 (1 -> 0) and samples T0 (1=inc, 0=dec).
    if (wheelPhase_ == 1) {
        // Deliver falling edge of T1 while holding T0 = direction
        wheelT1_ = false;
        wheelPhase_ = 0;
        return;
    }
    if (wheelQueue_ != 0) {
        if (wheelQueue_ > 0) {
            wheelT0_ = true;
            --wheelQueue_;
        } else {
            wheelT0_ = false;
            ++wheelQueue_;
        }
        wheelT1_ = true;
        wheelPhase_ = 1;
    }
}

void Sx240Board::stepMicroseconds(int microseconds) {
    if (!isReady() || microseconds <= 0) return;

    // Interleave Master & Slave in tight 10 us slices for cycle-accurate UART/interrupt sync.
    int remaining = microseconds;
    while (remaining > 0) {
        int slice = std::min(remaining, 10);
        // Carry actual 8051 instruction overshoot debt so neither CPU runs fast (~5% on 10 us slices) or drifts.
        const int mBudget = slice - masterCycleDebt_;
        if (mBudget > 0) masterCycleDebt_ = master_.runCycles(mBudget) - mBudget;
        else             masterCycleDebt_ -= slice;
        const int sBudget = slice - slaveCycleDebt_;
        if (sBudget > 0) slaveCycleDebt_ = slave_.runCycles(sBudget) - sBudget;
        else             slaveCycleDebt_ -= slice;

        // Update timed momentary button presses (in-place compaction, zero allocation)
        if (timedPressCount_ > 0) {
            size_t writeIdx = 0;
            for (size_t i = 0; i < timedPressCount_; ++i) {
                timedPresses_[i].remainingUs -= slice;
                if (timedPresses_[i].remainingUs > 0) {
                    if (writeIdx != i) timedPresses_[writeIdx] = timedPresses_[i];
                    ++writeIdx;
                }
            }
            timedPressCount_ = writeIdx;
        }

        if (extClkPulseUs_ > 0) {
            extClkPulseUs_ = std::max(0, extClkPulseUs_ - slice);
        }

        int0AccumUs_ += slice;
        while (int0AccumUs_ >= kMasterInt0PeriodUs) {
            int0AccumUs_ -= kMasterInt0PeriodUs;
            tickWheelOnInt0();
            master_.pulseInt0FallingEdge();
        }

        remaining -= slice;
    }
}

void Sx240Board::sendMidiByte(uint8_t byte) {
    master_.feedUartRx(byte);
}

void Sx240Board::sendMidiMessage(const uint8_t* data, size_t len) {
    if (!data) return;
    for (size_t i = 0; i < len; ++i) {
        master_.feedUartRx(data[i]);
    }
}

void Sx240Board::clearMidiHeldNotes(bool clearGateLatch) noexcept {
    std::memset(&nvram_[0x0F20], 0, 16); // Lower/seq (0x0F20..0x0F27) + Upper (0x0F28..0x0F2F)
    if (clearGateLatch) gateLatch_ = 0;
}

void Sx240Board::setPanelButton(int row, int bit, bool pressed) {
    if (row < 0 || row >= 6 || bit < 0 || bit >= 8) return;
    if (pressed) panelSwitches_[row] |= uint8_t(1u << bit);
    else panelSwitches_[row] &= uint8_t(~(1u << bit));
}

void Sx240Board::pressPanelButtonBriefly(int row, int bit, int holdMs) {
    if (row < 0 || row >= 6 || bit < 0 || bit >= 8) return;
    const int durationUs = std::clamp(holdMs, 0, 1000000) * 1000;
    for (size_t i = 0; i < timedPressCount_; ++i) {
        if (timedPresses_[i].row == row && timedPresses_[i].bit == bit) {
            timedPresses_[i].remainingUs = durationUs;
            return;
        }
    }
    if (durationUs <= 0 || timedPressCount_ >= timedPresses_.size()) return;
    timedPresses_[timedPressCount_++] = { row, bit, durationUs };
}

void Sx240Board::setMemoryProtectRelease(bool writeEnabled) {
    memProtectRelease_ = writeEnabled;
}

void Sx240Board::setKeyState(int keyIndex, bool down) {
    if (keyIndex < 0 || keyIndex >= 61) return;
    int row = keyIndex >> 3;
    int bit = keyIndex & 7;
    if (down) keyMatrix_[row] |= uint8_t(1u << bit);
    else keyMatrix_[row] &= uint8_t(~(1u << bit));
}

void Sx240Board::releaseAllKeys() {
    keyMatrix_.fill(0);
}

void Sx240Board::queueWheelDelta(int steps) {
    wheelQueue_ = std::clamp(wheelQueue_ + steps, -200, 200);
}

void Sx240Board::setPitchBendLever(float normalized) {
    pitchBendLever_ = std::clamp(normalized, -1.0f, 1.0f);
    // Map -1..+1 to 0x10..0xF0 (center 0x80 = 128, matches Slave 0x16F8 max delta 0x70 = 112!)
    int v = int(std::lround(128.0f + pitchBendLever_ * 112.0f));
    pitchBendTarget8_ = uint8_t(std::clamp(v, 0, 255));
}

void Sx240Board::pulseExtClock(int durationUs) {
    // 3-cycle NOP glitch filter in 1 kHz INT0 ISR, dual-edge 24 PPQN; 2 ms cleanly toggles past > 300 BPM.
    extClkPulseUs_ = std::max(1000, durationUs);
}

VoiceBoardState Sx240Board::getVoiceBoardState() const {
    VoiceBoardState st;
    uint32_t up = pits_[0].divisor(0);
    uint32_t lo = pits_[0].divisor(1);
    st.upperPrescaler = (up == 2 || up == 4 || up == 8) ? up : 4;
    st.lowerPrescaler = (lo == 2 || lo == 4 || lo == 8) ? lo : 4;

    for (int v = 0; v < 8; ++v) {
        uint8_t o1 = kDco1PitOffset[v];
        uint8_t o2 = kDco2PitOffset[v];
        st.dco1Div[v] = pits_[o1 >> 2].divisor(o1 & 3);
        st.dco1Seq[v] = pits_[o1 >> 2].channel(o1 & 3).writeSeq;
        st.dco2Div[v] = pits_[o2 >> 2].divisor(o2 & 3);
    }

    // 12 hardware ADSR clocks:
    // Upper VCF: 0x1018..1A (chip 6 ch 0..2), Upper VCA: 0x101C..1E (chip 7 ch 0..2)
    // Lower VCF: 0x1020..22 (chip 8 ch 0..2), Lower VCA: 0x1024..26 (chip 9 ch 0..2)
    for (int k = 0; k < 3; ++k) {
        st.upperVcfEgDiv[k] = pits_[6].divisor(k);
        st.upperVcaEgDiv[k] = pits_[7].divisor(k);
        st.lowerVcfEgDiv[k] = pits_[8].divisor(k);
        st.lowerVcaEgDiv[k] = pits_[9].divisor(k);
    }

    st.shDac = shDac_;
    st.latch2030 = latch2030_;
    st.latch2038 = latch2038_;
    st.gateLatch = gateLatch_;
    st.inhStrobeCount = inhStrobeCount_;
    return st;
}

void Sx240Board::setNvram(const uint8_t* data, size_t size) {
    if (!data) return;
    size_t n = std::min(size, nvram_.size());
    std::memcpy(nvram_.data(), data, n);
    ++patchNamesRev_;
}

Sx240Board::MachineSnapshot Sx240Board::saveSnapshot() const {
    MachineSnapshot s;
    s.master = master_.saveState();
    s.slave = slave_.saveState();
    s.nvram = nvram_;
    s.slaveRam = slaveRam_;
    for (size_t i = 0; i < pits_.size(); ++i)
        s.pits[i] = pits_[i].saveState();
    s.shDac = shDac_;
    s.latch2030 = latch2030_;
    s.latch2038 = latch2038_;
    s.memProtectRelease = memProtectRelease_ ? 1 : 0;
    s.pitchBendLever = pitchBendLever_;
    s.pitchBendTarget8 = pitchBendTarget8_;
    s.int0AccumUs = int0AccumUs_;
    s.panel = panel_;
    s.stage24 = stage24_;
    s.stage25 = stage25_;
    s.stage26 = stage26_;
    s.stage27 = stage27_;
    s.lastDispHighByte = lastDispHighByte_;
    return s;
}

void Sx240Board::loadSnapshot(const MachineSnapshot& s) {
    nvram_ = s.nvram;
    slaveRam_ = s.slaveRam;
    for (size_t i = 0; i < pits_.size(); ++i)
        pits_[i].loadState(s.pits[i]);
    shDac_ = s.shDac;
    latch2030_ = s.latch2030;
    latch2038_ = s.latch2038;
    panelSwitches_.fill(0);
    keyMatrix_.fill(0);
    timedPressCount_ = 0;
    wheelQueue_ = 0;
    wheelPhase_ = 0;
    wheelT1_ = false;
    wheelT0_ = false;
    extClkPulseUs_ = 0;
    coldResetPin_ = false;
    releaseCancelPedal_ = false;
    memProtectRelease_ = (s.memProtectRelease != 0);
    pitchBendLever_ = s.pitchBendLever;
    pitchBendTarget8_ = s.pitchBendTarget8;
    int0AccumUs_ = s.int0AccumUs;
    masterCycleDebt_ = 0;
    slaveCycleDebt_ = 0;
    panel_ = s.panel;
    stage24_ = s.stage24;
    stage25_ = s.stage25;
    stage26_ = s.stage26;
    stage27_ = s.stage27;
    lastDispHighByte_ = s.lastDispHighByte;
    master_.loadState(s.master);
    slave_.loadState(s.slave);
    clearMidiHeldNotes(true);
    if (isReady()) {
        // Prepend no-op CC 120=0: Tauntek 0x0A70 omits stock ROM's JNB 0x2E.7 guard, so CC 123's
        // value byte (0) would otherwise re-execute the prior CC in XRAM 0x00F1 with value 0.
        const uint8_t status = uint8_t(0xB0 | activeMidiChannel());
        const uint8_t allNotesOff[6] = { status, 120, 0, status, 123, 0 };
        sendMidiMessage(allNotesOff, sizeof(allNotesOff));
        stepMicroseconds(15000);
    }
    inhStrobeCount_ = 0;
    ++patchNamesRev_;
}

void Sx240Board::decodeVfdAsciiFixed(char* dst, size_t dstSize) const noexcept {
    if (dst == nullptr || dstSize == 0) return;
    const size_t n = std::min<size_t>(dstSize - 1, 8);
    // Column 7 is leftmost digit, Column 0 is rightmost digit!
    for (size_t pos = 0; pos < n; ++pos) {
        const int col = 7 - static_cast<int>(pos);
        const uint8_t hi = panel_.vfdHi[col];
        const uint8_t lo = panel_.vfdLo[col];
        char matched = '?';
        for (const auto& e : kKnownChars) {
            if (e.hi == hi && e.lo == lo) {
                matched = e.ch;
                break;
            }
        }
        dst[pos] = matched;
    }
    dst[n] = '\0';
}

std::string Sx240Board::decodeVfdAscii() const {
    char tmp[9]{};
    decodeVfdAsciiFixed(tmp, sizeof(tmp));
    return std::string(tmp);
}

int Sx240Board::activeParamMatrixIndex() const {
    for (int i = 0; i < 42; ++i) {
        uint8_t code = kParamMatrixCodes[i];
        int byteIdx = (code & 0x0F); // Master 0x22F1 writes to 0x0078 + lo (0x2501..0x2506)
        int bitIdx = (code >> 4) - 1;
        if (byteIdx >= 1 && byteIdx <= 6 && bitIdx >= 0 && bitIdx < 8) {
            if (panel_.paramLeds[byteIdx] & (1u << bitIdx)) {
                return i;
            }
        }
    }
    return -1;
}

uint8_t Sx240Board::computePatchChecksum(const uint8_t patch70[kPatchBytes]) noexcept {
    uint8_t sum = 0;
    for (size_t i = 0; i < kPatchBytes - 1; ++i) {
        sum = uint8_t(sum + patch70[i]);
    }
    return sum;
}

bool Sx240Board::unpackPatchSysexFrame(const uint8_t* frame146, size_t size,
                                       uint8_t outPatch70[kPatchBytes],
                                       uint8_t* outSlot) noexcept {
    if (frame146 == nullptr || outPatch70 == nullptr || size < kPatchFrameBytes) return false;
    if (frame146[0] != 0xF0 || frame146[1] != 0x40 || frame146[2] != 0x7E
        || frame146[3] != 0x06 || frame146[4] >= uint8_t(kNumPatches)
        || frame146[kPatchFrameBytes - 1] != 0xF7) {
        return false;
    }
    for (size_t k = 0; k < kPatchBytes; ++k) {
        const uint8_t lo = frame146[5 + k * 2];
        const uint8_t hi = frame146[6 + k * 2];
        if (((lo | hi) & 0xF0u) != 0) return false;
        outPatch70[k] = uint8_t(lo | (hi << 4));
    }
    if (outSlot != nullptr) *outSlot = frame146[4];
    return true;
}

std::string Sx240Board::decodePatchName(const uint8_t patch70[kPatchBytes]) {
    std::string name(8, ' ');
    if (patch70 == nullptr) return name;
    for (size_t pos = 0; pos < 8; ++pos) {
        name[pos] = decodePatchCharCode(patch70[7 - pos]);
    }
    return name;
}

std::string Sx240Board::readNvramPatchName(int program0to47) const {
    if (program0to47 < 0 || program0to47 >= 48) return "        ";
    return decodePatchName(&nvram_[0x0100 + program0to47 * 70]);
}

void Sx240Board::readAllPatchNames(std::array<std::array<char, 9>, 48>& out) const noexcept {
    for (size_t p = 0; p < 48; ++p) {
        const uint8_t* slot = &nvram_[0x0100 + p * 70];
        for (size_t pos = 0; pos < 8; ++pos) {
            out[p][pos] = decodePatchCharCode(slot[7 - pos]);
        }
        out[p][8] = '\0';
    }
}

void Sx240Board::syncActiveBuffersToSlave(bool upper, bool lower) noexcept {
    const bool ready = isReady();
    auto syncOne = [&](uint16_t base) {
        nvram_[base + 69] = computePatchChecksum(&nvram_[base]);
        if (!ready) return;
        for (size_t k = 0; k < 70; ++k) {
            slaveRam_[base + k] = uint8_t(nvram_[base + k] & 0x7F);
        }
    };
    if (upper) syncOne(0x0000);
    if (lower) syncOne(0x0080);
}

void Sx240Board::getActivePatchBuffers(uint8_t upper70[70], uint8_t lower70[70], uint8_t& modeByte) const noexcept {
    if (upper70 != nullptr) std::memcpy(upper70, &nvram_[0x0000], 70);
    if (lower70 != nullptr) std::memcpy(lower70, &nvram_[0x0080], 70);
    modeByte = nvram_[0x0046];
}

void Sx240Board::setActivePatchBuffers(const uint8_t* upper70, const uint8_t* lower70,
                                       uint8_t modeByte, bool applyMode) noexcept {
    const bool hasUpper = (upper70 != nullptr);
    const bool hasLower = (lower70 != nullptr);
    if (hasUpper) std::memmove(&nvram_[0x0000], upper70, 70);
    if (hasLower) std::memmove(&nvram_[0x0080], lower70, 70);
    if (applyMode) nvram_[0x0046] = modeByte;
    if (hasUpper || hasLower) syncActiveBuffersToSlave(hasUpper, hasLower);
}

void Sx240Board::copyUpperToLower() {
    std::memcpy(&nvram_[0x0080], &nvram_[0x0000], 70);
    syncActiveBuffersToSlave(false, true);
}

void Sx240Board::copyLowerToUpper() {
    std::memcpy(&nvram_[0x0000], &nvram_[0x0080], 70);
    syncActiveBuffersToSlave(true, false);
}

void Sx240Board::swapUpperLower() {
    std::array<uint8_t, 70> tmp{};
    std::memcpy(tmp.data(), &nvram_[0x0000], 70);
    std::memcpy(&nvram_[0x0000], &nvram_[0x0080], 70);
    std::memcpy(&nvram_[0x0080], tmp.data(), 70);
    syncActiveBuffersToSlave(true, true);
}

} // namespace sx240
