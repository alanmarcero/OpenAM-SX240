#pragma once

#include "BbdEnsemble.h"
#include "Ssm2044Filter.h"
#include "emu/Sx240Board.h"
#include <array>
#include <cstdint>

namespace sx240 {

// Circuit-level replication of the Kawai SX-240 SYN-54 Voice Board + ST-17 Ensemble Board.
// Driven directly from the emulated Slave 8031 CPU's live hardware outputs:
//   - 10x Intel 8253 PIT divisors (Upper/Lower prescalers, 8x DCO-1, 8x DCO-2, 12x EG clocks)
//   - 48x 10-bit S&H CD4051 DAC voltages (Slope CV, SSM2044 Cutoff/Res/EG/LFO, PW/PWM, HPF, VCA, Noise)
//   - Voice Gate Latch (0x3000) & Control Latches (0x2030, 0x2038)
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
    void processSampleMulti(const VoiceBoardState& hw, float& outL, float& outR,
                            float* upperOut, float* lowerOut);

    // Master and Lower output volumes (front panel VOLUME & LOWER sliders)
    void setMasterVolume(float vol) { masterVolume_ = std::clamp(vol, 0.0f, 1.5f); }
    float masterVolume() const { return masterVolume_; }
    void setLowerVolume(float vol) { lowerVolume_ = std::clamp(vol, 0.0f, 1.0f); }
    float lowerVolume() const { return lowerVolume_; }
    void setVintageDrift(float drift01) { vintageDriftScale_ = std::clamp(drift01, 0.0f, 1.0f) / 0.15; }

    // Diagnostic telemetry for UI voice indicators / oscilloscope
    uint8_t activeVoiceMask() const { return activeVoiceMask_; }
    float voiceEnvLevel(int v) const { return (v >= 0 && v < 8) ? float(voices_[v].vcaEnv) : 0.0f; }

private:
    // Circuit-level Kawai SX-210 / SX-240 Switched-Resistor ADSR:
    // Intel 8253 Mode 2 pulse stream + CD4066 bilateral switch + R1 = 3.3k + C1 = 100nF + TL082 + NJM4558
    struct SwitchedResistorAdsr {
        enum Stage { Idle, Attack, Decay, Release };
        Stage stage = Idle;
        double level = 0.0;
        bool lastGate = false;

        // Cached 1-pole alpha per stage divisor & sample rate (zero redundant std::exp())
        uint32_t cachedDiv = 0;
        double cachedSr = 0.0;
        double cachedAlpha = 0.0;

        void reset() {
            stage = Idle;
            level = 0.0;
            lastGate = false;
            cachedDiv = 0;
            cachedSr = 0.0;
            cachedAlpha = 0.0;
        }

        // Driven directly by exact 8253 Mode 2 divisor N (6 .. 65536 -> R_eff = 3.3k * N, C = 100nF)
        double process(bool gate, uint32_t atkDiv, uint32_t decDiv, uint32_t relDiv,
                       double peakCv, double sustainCv, double sr, double tol);
    };

    struct Voice {
        double dco1Phase = 0.0;
        double dco2Phase = 0.0;
        int subFlipFlop = 1; // CD4013 /2 flip-flop clocked on DCO-1 reset pulse

        // Analog AC-coupling cap & ultrasonic transistor-reset shaping states
        // When Pulse=OFF (shDac=1023 > 1000 ramp peak), comparator (V_ramp < V_pw) pins at +1.0 rail!
        double pulseAcState = 1.0;
        double brassAcState = 0.0;
        double brassLp1 = 0.0;      // 2-pole 16 kHz anti-aliasing LP inside 2x BRASS ring-mod path
        double brassLp2 = 0.0;
        double dcoUltrasonicLp = 0.0;
        double vcaCvThumpState = 0.0;

        SwitchedResistorAdsr vcfEg;
        SwitchedResistorAdsr vcaEg;
        double vcaEnv = 0.0;

        Ssm2044Filter vcf;

        // Subtle per-voice discrete 1984 analog component tolerances (~+/- 0.14% cutoff, +/- 0.8% EG)
        // Plus ultra-slow organic thermal drift phase (+/- 0.7 cents over 13..29s prime periods)
        double cutoffTol = 1.0;
        double egTol = 1.0;
        double gainTol = 1.0;
        double thermalPhase = 0.0;
        double thermalInc = 0.0;

        // Smoothed S&H capacitor CVs in VOLTS/COUNTS (pre-exponential converter, matching SYN-54!)
        double smoothCutoffCounts = 120.0;
        // 2-pole RC de-zippering on 122 Hz Timer-0 LFO/PWM S&H lines (~3.2 ms -> < -55 dBc zipper!)
        double smoothVcfLfo1 = 0.0, smoothVcfLfoCv = 0.0;
        double smoothRes = 0.0;
        double smoothPw1 = 1023.0, smoothPwDac = 1023.0;
        double smoothSlopeRatio = 1.0;

        // Cached Slope DAC exponential lookup (only recomputed when shDac[v] changes!)
        uint16_t lastSlopeDac = 0xFFFF;
        double cachedSlopeHz = 261.6255;
    };

    double sampleRate_ = 48000.0;
    float masterVolume_ = 0.85f;
    float lowerVolume_ = 1.0f;
    double vintageDriftScale_ = 1.0;
    uint8_t activeVoiceMask_ = 0;

    // Precomputed sample-rate-constant analog RC filter coefficients
    double cvSmooth_ = 0.03;
    double lfoSmooth_ = 0.008;      // ~3.2 ms 2-pole S&H RC filter rejects 122 Hz Timer-0 LFO stepping!
    double acAlpha_ = 0.0008;       // ~6 Hz pulse comparator 0.47uF AC coupling
    double brassAcAlpha_ = 0.0026;  // ~22 Hz ring-mod 0.1uF AC coupling (blocks sub-sonic f2-f1 throb!)
    double brassLp2xAlpha_ = 0.65;  // 2-pole ~16 kHz anti-alias filter inside 2x BRASS ring modulator
    double slewAlpha_ = 0.85;
    double thumpAlpha_ = 0.008;
    double noiseLpAlpha_ = 0.85;
    double noiseHpAlpha_ = 0.004;
    double noiseGain_ = 1.0;        // Sample-rate-invariant avalanche noise spectral density scaling

    std::array<Voice, 8> voices_{};
    OtaHighPassFilter upperHpf_;
    OtaHighPassFilter lowerHpf_;
    OtaHighPassFilter dcBlockL_;
    OtaHighPassFilter dcBlockR_;

    // Single physical ST-17 Triple-Phase 3x MN3009 BBD Ensemble board with independent
    // Upper/Lower analog FET routing switches driven by Slave latch 0x2030 bits 7 & 6!
    BbdEnsemble ensemble_;
    double ensSwitchAlpha_ = 0.0026;
    double upperEnsSend_ = 0.0;
    double lowerEnsSend_ = 0.0;

    // Smoothed bus-level S&H CVs (2-pole RC on VCA LFO bus eliminates 122 Hz tremolo zippering!)
    double smoothUpperVca1_ = 0.0, smoothUpperVca_ = 0.0;
    double smoothLowerVca1_ = 0.0, smoothLowerVca_ = 0.0;
    double smoothUpperNoise_ = 0.0;
    double smoothLowerNoise_ = 0.0;

    // Reverse-biased 2SC536 transistor avalanche white noise generator + analog RC bandwidth filter
    uint32_t noiseState_ = 0x12345678u;
    double noiseLpState_ = 0.0;
    double noiseHpState_ = 0.0;

    static inline double polyBlep2(double t, double dt);
    static inline double polyBlep4(double t, double dt);
    static inline double polyBlamp2(double t, double dt);
    static inline double fastExp2(double x);
    inline double nextAnalogNoise();
    static inline double dacNorm(uint16_t raw10) {
        return std::clamp((1023.0 - double(raw10 & 0x3FF)) / 1023.0, 0.0, 1.0);
    }
};

} // namespace sx240
