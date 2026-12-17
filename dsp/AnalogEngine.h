#pragma once

#include "BbdEnsemble.h"
#include "Ssm2044Filter.h"
#include "emu/Sx240Board.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace sx240 {

// Circuit-level replication of the Kawai SX-240 SYN-54 Voice Board + ST-17 Ensemble Board.
// Driven directly from the emulated Slave 8031 CPU's live hardware outputs:
//   - 10x Intel 8253 PIT divisors (Upper/Lower prescalers, 8x DCO-1, 8x DCO-2, 12x EG clocks)
//   - 48x 10-bit S&H CD4051 DAC voltages (Slope CV, SSM2044 Cutoff/Res/EG/LFO, PW/PWM, HPF, VCA, Noise)
//   - Voice Gate Latch (0x3000) & Control Latches (0x2030, 0x2038)
class AnalogEngine {
public:
    // Exact hardware 4.000 MHz master DCO clock feeding 8253 prescalers
    static constexpr double kDcoMasterClockHz = 4000000.0;

    AnalogEngine();

    void setSampleRate(double sampleRate);
    void reset();

    // Render one stereo audio sample from the current live hardware state
    void processSample(const VoiceBoardState& hw, float& outL, float& outR);
    void processSampleMulti(const VoiceBoardState& hw, float& outL, float& outR,
                            float* upperOut, float* lowerOut);

    // Master and Lower output volumes (front panel VOLUME & LOWER sliders)
    void setMasterVolume(float vol) { masterVolume_ = std::clamp(vol, 0.0f, 1.5f); }
    float masterVolume() const { return masterVolume_; }
    void setLowerVolume(float vol) { lowerVolume_ = std::clamp(vol, 0.0f, 1.0f); }
    float lowerVolume() const { return lowerVolume_; }
    void setVintageDrift(float drift01);
    void setDcoClockScale(double scale) noexcept { dcoClockScale_ = std::clamp(scale, 0.5, 1.5); }

    // Diagnostic telemetry for UI voice indicators / oscilloscope
    uint8_t activeVoiceMask() const noexcept { return activeVoiceMask_; }
    uint8_t lowerVoiceMask() const noexcept { return lowerVoiceMask_; }
    float voiceEnvLevel(int v) const noexcept { return (v >= 0 && v < 8) ? float(voices_[v].vcaEnv) : 0.0f; }

private:
    // 1-pole 1-zero matched-Z LPF (exact unity DC and exact analog Nyquist magnitude)
    struct MatchedOnePoleLp {
        double b0 = 1.0, b1 = 0.0, a1 = 0.0, x1 = 0.0, y1 = 0.0;
        void setCutoff(double fcHz, double sr) noexcept {
            constexpr double kTwoPi = 6.28318530717958647692;
            const double fc = std::max(1.0, fcHz);
            a1 = std::exp(-kTwoPi * fc / sr);
            const double rNyq = 1.0 / std::hypot(1.0, (0.5 * sr) / fc);
            const double c = 0.5 * rNyq * (1.0 + a1);
            b0 = 0.5 * (1.0 - a1) + c;
            b1 = 0.5 * (1.0 - a1) - c;
        }
        void reset() noexcept { x1 = y1 = 0.0; }
        inline double process(double x) noexcept {
            const double y = b0 * x + b1 * x1 + a1 * y1;
            x1 = x;
            y1 = (std::abs(y) < 1e-24) ? 0.0 : y;
            return y;
        }
    };
    // Circuit-level Kawai SX-210 / SX-240 Switched-Resistor ADSR:
    // Intel 8253 Mode 2 pulse stream + CD4066 bilateral switch + R1 = 3.3k + C1 = 100nF + TL082 + NJM4558
    struct SwitchedResistorAdsr {
        enum Stage { Idle, Attack, Decay, Release };
        Stage stage = Idle;
        double level = 0.0;
        double retrigKick = 0.0;
        bool lastGate = false;

        // Cached 1-pole alpha per stage divisor, switch count, & sample rate (zero redundant std::exp())
        uint32_t cachedDiv = 0;
        bool cachedIsAttack = false;
        double cachedSr = 0.0;
        double cachedTol = 0.0;
        double cachedAlpha = 0.0;
        double cachedKickDecay = 0.0;

        void reset() {
            stage = Idle;
            level = 0.0;
            retrigKick = 0.0;
            lastGate = false;
            cachedDiv = 0;
            cachedIsAttack = false;
            cachedSr = 0.0;
            cachedTol = 0.0;
            cachedAlpha = 0.0;
            cachedKickDecay = 0.0;
        }

        // Driven directly by exact 8253 Mode 2 divisor N (6 .. 65536 -> R_eff = 3.3k * N, C = 100nF)
        double process(bool gate, uint32_t atkDiv, uint32_t decDiv, uint32_t relDiv,
                       double peakCv, double sustainCv, double sr, double tol);
    };

    struct Voice {
        double dco1Phase = 0.0;
        double dco2Phase = 0.0;
        uint32_t activeDco1Div = 0;
        uint32_t activeDco2Div = 0;
        int subFlipFlop = 1; // CD4013 /2 flip-flop clocked on DCO-1 reset pulse

        // Shared passive-mixer 10 uF AC-coupling capacitor voltage (V)
        double mixerCapV = 0.0;
        bool mixerInitialized = false;

        SwitchedResistorAdsr vcfEg;
        SwitchedResistorAdsr vcaEg;
        double vcaEnv = 0.0;

        Ssm2044Filter vcf;
        OtaHighPassFilter vcaInHp; // 5.89 Hz (1 uF / 27k) 2SA798 VCA input coupling HPF
        MatchedOnePoleLp i42Lp;    // 23.4 kHz (6.8k || 1 nF) I42 summing LPF

        // Subtle per-voice discrete 1984 analog component tolerances (~+/- 0.14% cutoff, +/- 0.8% EG)
        // Plus ultra-slow organic thermal drift phase (+/- 0.7 cents over 13..29s prime periods)
        double cutoffTol = 1.0;
        double egTol = 1.0;
        double gainTol = 1.0;
        double thermalPhase = 0.0;
        double thermalInc = 0.0;

        double smoothRes = 0.0;
        double smoothSlopeRatio = 1.0;

        // Cached Slope DAC exponential lookup (only recomputed when shDac[v] changes!)
        uint16_t lastSlopeDac = 0xFFFF;
        double cachedSlopeHz = 261.6255;
    };

    double sampleRate_ = 48000.0;
    float masterVolume_ = 0.85f;
    float lowerVolume_ = 0.35f; // SYN-55 10kB + 1k unity balance point (-0.12 dB vs Upper 0.7241)
    double smoothMasterVol_ = 0.85;
    double smoothLowerVol_ = 0.35;
    double dcoClockScale_ = 1.0;
    double vintageDriftScale_ = 1.0;
    uint8_t activeVoiceMask_ = 0;
    uint8_t lowerVoiceMask_ = 0;

    // Precomputed sample-rate-constant analog RC filter coefficients
    double volSmoothAlpha_ = 0.0046; // 4.5 ms master/lower slider smoothing
    double cvSmooth_ = 0.03;
    double busVcaSmooth_ = 0.014;    // 1.5 ms 1-pole Bus VCA S&H RC (15k * 100 nF)
    double idleDecay_ = 0.992;       // 2.6 ms sample-rate-independent idle bleed
    double noiseGain_ = 1.0;         // Sample-rate-invariant avalanche noise spectral density scaling

    // INH mute strobe one-shot (192k * 0.47 uF = 90.24 ms recharge -> 62.55 ms; 12k * 0.47 uF = 5.64 ms fade)
    uint32_t lastInhStrobeCount_ = 0;
    double inhCap_ = 1.0;
    bool inhMuted_ = false;
    double inhMuteGain_ = 1.0;
    double inhChargeAlpha_ = 0.00023;
    double inhFadeAlpha_ = 0.0037;

    // Per-group (A/B/C) TL082S feedback-loop asymmetric slew states in volts (27k + 10 uF BP)
    std::array<double, 3> groupVcfLfoV_{ 2.25, 2.25, 2.25 };
    std::array<double, 3> groupPwV_{ 0.0, 0.0, 0.0 };

    std::array<Voice, 8> voices_{};
    OtaHighPassFilter upperHpf_;
    OtaHighPassFilter lowerHpf_;
    OtaHighPassFilter dcBlockL_;
    OtaHighPassFilter dcBlockR_;
    OtaHighPassFilter dcBlockUpper_;
    OtaHighPassFilter dcBlockLower_;
    MatchedOnePoleLp mainLpL_; // 7234.3 Hz I2 NJM4556D output LPF (220k || 100 pF)
    MatchedOnePoleLp mainLpR_;

    // Single physical ST-17 Triple-Phase 3x MN3009 BBD Ensemble board with independent
    // Upper/Lower analog FET routing switches driven by Slave latch 0x2030 bits 7 & 6!
    BbdEnsemble ensemble_;
    double ensSwitchAlpha_ = 0.0026;
    double upperEnsSend_ = 0.0;
    double lowerEnsSend_ = 0.0;

    // Smoothed bus-level S&H CVs
    double smoothUpperHpf_ = 0.0;
    double smoothLowerHpf_ = 0.0;
    double smoothUpperVca_ = 0.0;
    double smoothLowerVca_ = 0.0;
    double smoothUpperNoise_ = 0.0;
    double smoothLowerNoise_ = 0.0;

    // Reverse-biased 2SC536 transistor avalanche white noise generator + analog bandwidth filters
    uint32_t noiseState_ = 0x12345678u;
    OtaHighPassFilter noiseHp1_;
    OtaHighPassFilter noiseHp2_;
    MatchedOnePoleLp noiseLp_;

    void applyVintageTolerances();
    static inline double polyBlep2(double t, double dt);
    static inline double polyBlep4(double t, double dt);
    static inline double bandlimitedPulse(double phase, double dt, double dutyHigh);
    static inline double fastExp2(double x);
    inline double nextAnalogNoise();
    static inline double dacNorm(uint16_t raw10) {
        return std::clamp((1023.0 - double(raw10 & 0x3FF)) / 1023.0, 0.0, 1.0);
    }
};

} // namespace sx240
