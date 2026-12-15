#pragma once

#include "BbdEnsemble.h"
#include "Ssm2044Filter.h"
#include "emu/Sx240Board.h"
#include <array>
#include <cstdint>

namespace sx240 {

// Component-level analog voice & output board replication for the Kawai SX-240.
// Driven directly by the live hardware state exported by the emulated Slave 8031 CPU:
//   - 10x 8253 PIT divisors (DCO1, DCO2, Upper/Lower prescalers, 12x ADSR clocks)
//   - 48x 10-bit S&H DAC CVs (Cutoff, Resonance, PW/PWM, VCF/VCA EG, HPF, Noise, Switches)
//   - 8-bit Voice Gate Latch (0x3000) & Control Latches (0x2030, 0x2038)
class AnalogEngine {
public:
    // Master VCO clock feeding 8253 prescalers (calibrated to A4 = 440.00 Hz in 8' mode):
    // Slave pitch table A = 36294, shift 4 -> div = 2268.375; 440 * 4 * 2268.375 = 3,992,340 Hz
    static constexpr double kDcoMasterClockHz = 3992340.0;

    AnalogEngine();

    void setSampleRate(double sampleRate);
    void reset();

    // Render one stereo audio sample from the current live hardware state
    void processSample(const VoiceBoardState& hw, float& outL, float& outR);

    // Master output volume (front panel Master Volume pot, 0.0 .. 1.0)
    void setMasterVolume(float vol) { masterVolume_ = std::clamp(vol, 0.0f, 1.5f); }
    float masterVolume() const { return masterVolume_; }

    // Diagnostic telemetry for UI voice indicators / oscilloscope
    uint8_t activeVoiceMask() const { return activeVoiceMask_; }
    float voiceEnvLevel(int v) const { return (v >= 0 && v < 8) ? float(voices_[v].vcaEnv) : 0.0f; }

private:
    struct SwitchedCapAdsr {
        enum Stage { Idle, Attack, Decay, Release };
        Stage stage = Idle;
        double level = 0.0;
        bool lastGate = false;

        void reset() {
            stage = Idle;
            level = 0.0;
            lastGate = false;
        }

        // Driven directly by 8253 PIT Attack/Decay/Release clock divisors + S&H Peak/Sustain CVs
        double process(bool gate, uint32_t atkDiv, uint32_t decDiv, uint32_t relDiv,
                       double peakCv, double sustainCv, double sr, double tol);
    };

    struct Voice {
        double dco1Phase = 0.0;
        double dco2Phase = 0.0;
        int subFlipFlop = 1; // /2 flip-flop clocked on DCO1 reset!
        uint32_t lastDco1Seq = 0;

        SwitchedCapAdsr vcfEg;
        SwitchedCapAdsr vcaEg;
        double vcaEnv = 0.0;

        Ssm2044Filter vcf;

        // Subtle per-voice analog component tolerances (real discrete voice cards!)
        double cutoffTol = 1.0;
        double egTol = 1.0;
        double gainTol = 1.0;

        // Smoothed CVs (modeling real S&H capacitor RC smoothing ~0.6 ms)
        double smoothCutoff = 0.0;
        double smoothRes = 0.0;
        double smoothPw = 0.5;
    };

    struct OnePoleHpf {
        double x1 = 0.0;
        double y1 = 0.0;
        void reset() { x1 = y1 = 0.0; }
        double process(double x, double cutoffHz, double sr);
    };

    double sampleRate_ = 48000.0;
    float masterVolume_ = 0.85f;
    uint8_t activeVoiceMask_ = 0;

    std::array<Voice, 8> voices_{};
    OnePoleHpf upperHpf_;
    OnePoleHpf lowerHpf_;
    BbdEnsemble upperEnsemble_;
    BbdEnsemble lowerEnsemble_;

    // Smoothed bus-level CVs
    double smoothUpperVca_ = 0.0;
    double smoothLowerVca_ = 0.0;
    double smoothUpperNoise_ = 0.0;
    double smoothLowerNoise_ = 0.0;

    // White noise LFSR / xorshift generator (analog transistor noise source)
    uint32_t noiseState_ = 0x12345678u;

    static inline double polyBlep(double t, double dt);
    inline double nextWhiteNoise();
    static inline double dacNorm(uint16_t raw10) {
        return std::clamp((1023.0 - double(raw10 & 0x3FF)) / 1023.0, 0.0, 1.0);
    }
};

} // namespace sx240
