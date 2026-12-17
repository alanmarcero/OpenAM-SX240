#pragma once

#include <array>
#include <cstdint>

namespace sx240 {

// Intel 8253 Programmable Interval Timer (3 independent 16-bit counters per chip).
// The Kawai SX-240 uses ten 8253 chips (30 counters total) mapped at Slave XRAM 0x1000..0x1027:
//   - 0x1000: Upper DCO master clock prescaler (/2 = 4', /4 = 8', /8 = 16')
//   - 0x1001: Lower DCO master clock prescaler (/2 = 4', /4 = 8', /8 = 16')
//   - 0x1002,05,08,0A,0D,10,12,15: Voices 0..7 DCO1 sawtooth core (Mode 2 rate generator)
//   - 0x1004,06,09,0C,0E,11,14,16: Voices 0..7 DCO2 square wave (Mode 3 square wave)
//   - 0x1018..0x101A: Upper VCF EG Attack / Decay / Release switched-cap clocks
//   - 0x101C..0x101E: Upper VCA EG Attack / Decay / Release switched-cap clocks
//   - 0x1020..0x1022: Lower VCF EG Attack / Decay / Release switched-cap clocks
//   - 0x1024..0x1026: Lower VCA EG Attack / Decay / Release switched-cap clocks
class Pit8253 {
public:
    struct Channel {
        uint8_t mode = 2;       // 0..5
        uint8_t rwMode = 3;     // 1=LSB, 2=MSB, 3=LSB then MSB
        bool expectMsb = false;
        uint8_t pendingLsb = 0;
        uint16_t reload = 0;    // 0 means 65536 on 8253
        bool loaded = false;
        uint32_t writeSeq = 0;  // increments whenever reload changes (e.g. phase reset / new note)
    };

    void reset() {
        for (auto& c : ch_) c = Channel{};
    }

    void write(uint8_t reg, uint8_t val) {
        reg &= 3;
        if (reg == 3) {
            // Control Word Register
            uint8_t sc = (val >> 6) & 3;
            if (sc >= 3) return;
            uint8_t rw = (val >> 4) & 3;
            uint8_t m = (val >> 1) & 7;
            if (m >= 6) m &= 3; // 6->2, 7->3 per 8253 spec
            if (rw != 0) {
                ch_[sc].rwMode = rw;
                ch_[sc].mode = m;
                ch_[sc].expectMsb = false;
                ch_[sc].pendingLsb = 0;
                ch_[sc].loaded = false;
            }
            return;
        }
        auto& c = ch_[reg];
        if (c.rwMode == 1) {
            c.reload = val;
            c.loaded = true;
            ++c.writeSeq;
        } else if (c.rwMode == 2) {
            c.reload = uint16_t(val) << 8;
            c.loaded = true;
            ++c.writeSeq;
        } else if (c.rwMode == 3) {
            if (!c.expectMsb) {
                c.pendingLsb = val;
                c.expectMsb = true;
            } else {
                c.reload = uint16_t(c.pendingLsb) | (uint16_t(val) << 8);
                c.expectMsb = false;
                c.loaded = true;
                ++c.writeSeq;
            }
        }
    }

    uint32_t divisor(int channel) const {
        if (channel < 0 || channel >= 3) return 0;
        const auto& c = ch_[channel];
        if (!c.loaded) return 0;
        return c.reload == 0 ? 65536u : uint32_t(c.reload);
    }

    // Exact 8253 Mode 3 square-wave high duty: (N+1)/2 high vs (N-1)/2 low for odd N; 0.5 for even N or <= 1.
    static constexpr double mode3Duty(uint32_t div) noexcept {
        if (div <= 1u) return 0.5;
        return double((div + 1u) >> 1) / double(div);
    }

    const Channel& channel(int idx) const { return ch_[(idx >= 0 && idx < 3) ? idx : 0]; }
    std::array<Channel, 3> saveState() const { return ch_; }
    void loadState(const std::array<Channel, 3>& state) { ch_ = state; }

private:
    std::array<Channel, 3> ch_{};
};

} // namespace sx240
