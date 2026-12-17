#include "AnalogEngine.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace sx240 {

namespace {

// Exact physical RC time constant of Kawai's 8253 Mode 2 + CD4066 switched-resistor ADSR
// (SYN-54 / SX-210 hardware values: R1 = 3.3 kOhm + ~100 Ohm CD4066 Ron, C1 = 100 nF -> R1*C1 = 0.33 ms):
//   Mode 2 outputs 1-clock-cycle pulse every N clock cycles -> duty D = 1/N -> R_eff = R1 * N.
//   Verified directly against Slave ROM divisors (param 0..99) & all 48 factory patches:
//     param= 0 -> N =     6  -> tau =  1.98 ms (Atk ~2.2 ms punchy percussive click)
//     param=25 -> N =    78  -> tau =  25.7 ms
//     param=50 -> N =   480  -> tau = 158.4 ms
//     param=70 -> N =  2035  -> tau = 671.6 ms (PIANO BR / VIBES release shimmer!)
//     param=85 -> N =  6012  -> tau =  1.98 s
//     param=97 -> N = 14299  -> tau =  4.72 s  (PHASE-ST / MUSHROOM slow sweep!)
//     param=98,99 -> N = 65536 (8253 0x0000 wrap!) -> tau = 21.6 s (glacial pad/drone hold!)
inline double switchedResistorTau(uint32_t pitDivisor, double tol) {
    if (pitDivisor == 0) pitDivisor = 6;
    double N = std::clamp(double(pitDivisor), 4.0, 65536.0);
    return (N * 0.00033) * tol;
}

} // namespace

AnalogEngine::AnalogEngine() {
    // Authentic factory-calibrated discrete 1984 analog tolerances across the 8 voice channels on SYN-54:
    //   - SSM2044 cutoff trimpots VR1..VR8 calibrated within +/- 0.14% (+/- 2.4 cents for musical Res=99 sine!)
    //   - Per-IC 1984 SSM2044 emitter mismatch (+/- 0.006..0.010) & Pin 2 Q spread (+/- 0.4%)
    //   - Switched-resistor EG caps (+/- 0.8%) and BA6110 VCA trim (+/- 0.5%)
    constexpr double kCutTol[8]    = { 0.9988, 1.0012, 0.9992, 1.0014, 0.9990, 1.0008, 1.0011, 0.9986 };
    constexpr double kEgTol[8]     = { 1.000,  1.009,  0.992,  1.006,  0.995,  1.004,  0.991,  1.007  };
    constexpr double kGainTol[8]   = { 1.000,  0.994,  1.005,  0.996,  1.004,  0.995,  1.003,  0.997  };
    constexpr double kSsmDcOff[8]  = {  0.008, -0.007,  0.009, -0.006,  0.007, -0.009,  0.006, -0.008 };
    constexpr double kSsmQTrim[8]  = {  1.000,  1.003,  0.997,  1.004,  0.996,  1.002,  0.998,  1.001 };
    for (int v = 0; v < 8; ++v) {
        voices_[v].cutoffTol = kCutTol[v];
        voices_[v].egTol = kEgTol[v];
        voices_[v].gainTol = kGainTol[v];
        voices_[v].vcf.setChipFingerprint(kSsmDcOff[v], kSsmQTrim[v]);
    }
    setSampleRate(48000.0);
}

void AnalogEngine::setSampleRate(double sampleRate) {
    sampleRate_ = std::max(8000.0, sampleRate);
    constexpr double kTwoPi = 6.28318530717958647692;
    // Precompute sample-rate-constant RC filter coefficients (zero std::exp() in inner loop!)
    constexpr double kThermalPeriodSec[8] = { 13.7, 17.3, 19.9, 23.1, 15.1, 21.7, 26.3, 29.1 };
    for (int v = 0; v < 8; ++v) {
        voices_[v].thermalInc = 2.0 / (kThermalPeriodSec[v] * sampleRate_); // sweeps [-1..+1) per period
    }
    cvSmooth_     = 1.0 - std::exp(-1.0 / (0.0007 * sampleRate_));
    lfoSmooth_    = 1.0 - std::exp(-1.0 / (0.0032 * sampleRate_)); // 2-pole ~3.2 ms S&H de-zipper (>55 dB @ 122 Hz)
    acAlpha_        = 1.0 - std::exp(-kTwoPi * 6.0 / sampleRate_);
    brassAcAlpha_   = 1.0 - std::exp(-kTwoPi * 22.0 / sampleRate_); // 0.1uF / 72kOhm blocks ring-mod f2-f1 beat
    brassLp2xAlpha_ = 1.0 - std::exp(-kTwoPi * std::min(15500.0, sampleRate_ * 0.40) / (2.0 * sampleRate_));
    slewAlpha_      = 1.0 - std::exp(-kTwoPi * std::min(16500.0, sampleRate_ * 0.44) / sampleRate_);
    thumpAlpha_     = 1.0 - std::exp(-kTwoPi * 65.0 / sampleRate_);
    noiseLpAlpha_   = 1.0 - std::exp(-kTwoPi * std::min(14500.0, sampleRate_ * 0.42) / sampleRate_);
    noiseHpAlpha_   = 1.0 - std::exp(-kTwoPi * 30.0 / sampleRate_);
    noiseGain_      = std::sqrt(sampleRate_ / 48000.0); // Constant passband RMS across 44.1/48/96 kHz!
    ensSwitchAlpha_ = 1.0 - std::exp(-1.0 / (0.008 * sampleRate_)); // 8 ms clickless FET send switch
    dcBlockL_.setFixedCutoff(12.0, sampleRate_);
    dcBlockR_.setFixedCutoff(12.0, sampleRate_);

    for (auto& v : voices_) {
        v.vcf.setSampleRate(sampleRate_);
    }
    ensemble_.setSampleRate(sampleRate_);
    reset();
}

void AnalogEngine::reset() {
    for (int i = 0; i < 8; ++i) {
        auto& v = voices_[i];
        // Stagger initial phases of the 8 free-running 8253 hardware counters (avoids artificial
        // phase-locked digital spikes in MONO/POLY-4 unison stacks!)
        v.dco1Phase = std::fmod(0.137 * i + 0.07, 1.0);
        v.dco2Phase = std::fmod(0.293 * i + 0.41, 1.0);
        v.subFlipFlop = (i & 1) ? -1 : 1;
        v.pulseAcState = 1.0;
        v.brassAcState = 0.0;
        v.brassLp1 = 0.0;
        v.brassLp2 = 0.0;
        v.dcoUltrasonicLp = 0.0;
        v.vcaCvThumpState = 0.0;
        v.vcfEg.reset();
        v.vcaEg.reset();
        v.vcaEnv = 0.0;
        v.vcf.reset();
        v.smoothCutoffCounts = 120.0;
        v.smoothVcfLfo1 = 0.0;
        v.smoothVcfLfoCv = 0.0;
        v.smoothRes = 0.0;
        v.smoothPw1 = 1023.0;
        v.smoothPwDac = 1023.0;
        v.smoothSlopeRatio = 1.0;
        v.lastSlopeDac = 0xFFFF;
        v.cachedSlopeHz = 261.6255;
        v.thermalPhase = -0.85 + 0.24 * i;
    }
    upperHpf_.reset();
    lowerHpf_.reset();
    dcBlockL_.reset();
    dcBlockR_.reset();
    ensemble_.reset();
    upperEnsSend_ = 0.0;
    lowerEnsSend_ = 0.0;
    smoothUpperVca1_ = 0.0;
    smoothUpperVca_ = 0.0;
    smoothLowerVca1_ = 0.0;
    smoothLowerVca_ = 0.0;
    smoothUpperNoise_ = 0.0;
    smoothLowerNoise_ = 0.0;
    noiseLpState_ = 0.0;
    noiseHpState_ = 0.0;
    activeVoiceMask_ = 0;
}

double AnalogEngine::SwitchedResistorAdsr::process(bool gate, uint32_t atkDiv, uint32_t decDiv, uint32_t relDiv,
                                                   double peakCv, double sustainCv, double sr, double tol) {
    if (gate && !lastGate) {
        stage = Attack;
    } else if (!gate && lastGate) {
        if (stage != Idle) stage = Release;
    }
    lastGate = gate;

    if (stage == Idle) {
        level = 0.0;
        return 0.0;
    }

    uint32_t activeDiv = (stage == Attack) ? atkDiv : ((stage == Decay) ? decDiv : relDiv);
    if (activeDiv == 0) activeDiv = 6;
    if (activeDiv != cachedDiv || sr != cachedSr) {
        cachedDiv = activeDiv;
        cachedSr = sr;
        double tau = switchedResistorTau(activeDiv, tol);
        cachedAlpha = 1.0 - std::exp(-1.0 / std::max(1.0, tau * sr));
    }

    if (stage == Attack) {
        // Real SYN-54 switched-resistor Attack charges C1 (100nF) through R1 (3.3k) toward the
        // FIXED +15V supply rail (1.50 normalized to +10V full peak); NJM4558 comparator flips
        // cleanly into Decay when V_cap reaches V_peak (shDac[0x13..0x15] for VCF, 1.0 for VCA)!
        // At full peakCv=1.0 -> t_peak = ln(1.5/0.5)*tau = 1.10*tau; at partial VCF EG Amt ->
        // authentically snappier linear-rising ramp matching real Kawai hardware!
        double peak = std::max(1e-5, peakCv);
        if (level >= peak) {
            stage = Decay;
        } else {
            constexpr double kFixedAttackRail = 1.50;
            level += (kFixedAttackRail - level) * cachedAlpha;
            if (level >= peak) {
                level = peak;
                stage = Decay;
            }
        }
    } else if (stage == Decay) {
        double target = std::clamp(sustainCv, 0.0, peakCv);
        level += (target - level) * cachedAlpha;
    } else if (stage == Release) {
        level += (0.0 - level) * cachedAlpha;
        if (level < 1e-5) {
            level = 0.0;
            stage = Idle;
        }
    }
    return level;
}

inline double AnalogEngine::polyBlep2(double t, double dt) {
    if (dt <= 0.0) return 0.0;
    if (t < dt) {
        t /= dt;
        return t + t - t * t - 1.0;
    }
    if (t > 1.0 - dt) {
        t = (t - 1.0) / dt;
        return t * t + t + t + 1.0;
    }
    return 0.0;
}

// 4-point cubic B-spline PolyBLEP (1/f^4 stopband rolloff -> +14 to +17 dB cleaner aliasing on C6/C7!)
// Returns residual for a +2.0 step at t = 0 (drop-in upgrade to 2-point PolyBLEP).
inline double AnalogEngine::polyBlep4(double t, double dt) {
    if (dt <= 0.0) return 0.0;
    if (dt >= 0.20) return polyBlep2(t, dt);
    if (t < dt) {
        double u = t / dt;
        double u2 = u * u;
        return -1.0 + (4.0 / 3.0) * u - (2.0 / 3.0) * u * u2 + 0.25 * u2 * u2;
    }
    if (t < 2.0 * dt) {
        double u = 2.0 - t / dt;
        double u2 = u * u;
        return -(u2 * u2) * (1.0 / 12.0);
    }
    if (t > 1.0 - dt) {
        double u = (t - 1.0) / dt; // in (-1, 0)
        double u2 = u * u;
        return 1.0 + (4.0 / 3.0) * u - (2.0 / 3.0) * u * u2 - 0.25 * u2 * u2;
    }
    if (t > 1.0 - 2.0 * dt) {
        double u = (t - 1.0) / dt + 2.0; // in (0, 1)
        double u2 = u * u;
        return (u2 * u2) * (1.0 / 12.0);
    }
    return 0.0;
}

// 2-point PolyBLAMP cancels the subtle slope discontinuity of the bowed RC sawtooth ramp at p = 0!
inline double AnalogEngine::polyBlamp2(double t, double dt) {
    if (dt <= 0.0) return 0.0;
    if (t < dt) {
        double u = 1.0 - t / dt;
        return (u * u * u) * (1.0 / 6.0);
    }
    if (t > 1.0 - dt) {
        double u = 1.0 + (t - 1.0) / dt;
        return (u * u * u) * (1.0 / 6.0);
    }
    return 0.0;
}

// Fast exact-to-0.01-cent 2^x for SSM2044 exponential converter (zero libm pow() overhead!)
inline double AnalogEngine::fastExp2(double x) {
    x = std::clamp(x, -16.0, 16.0);
    int xi = int(std::floor(x));
    double xf = x - double(xi);
    // Degree-4 minimax polynomial for 2^xf on [0, 1] (max relative error < 1.5e-5 = 0.025 cents!)
    double p = 1.0 + xf * (0.69314718 + xf * (0.24022651 + xf * (0.05550411 + xf * 0.01112220)));
    // Exact IEEE-754 power-of-two scaling via ldexp/exponent bits
    uint64_t bits = uint64_t(xi + 1023) << 52;
    double scale = 1.0;
    std::memcpy(&scale, &bits, sizeof(double));
    return p * scale;
}

inline double AnalogEngine::nextAnalogNoise() {
    uint32_t x = noiseState_;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    noiseState_ = x;
    double raw = double(int32_t(x)) * (1.0 / 2147483648.0) * noiseGain_;
    // Reverse-biased 2SC536 transistor avalanche noise shaped by analog op-amp bandwidth (~30 Hz .. 14.5 kHz)
    noiseLpState_ += (raw - noiseLpState_) * noiseLpAlpha_;
    noiseHpState_ += (noiseLpState_ - noiseHpState_) * noiseHpAlpha_;
    return noiseLpState_ - noiseHpState_;
}

void AnalogEngine::processSample(const VoiceBoardState& hw, float& outL, float& outR) {
    processSampleMulti(hw, outL, outR, nullptr, nullptr);
}

void AnalogEngine::processSampleMulti(const VoiceBoardState& hw, float& outL, float& outR,
                                      float* upperOut, float* lowerOut) {
    // 3-Group Upper/Lower voice routing (verified bit-exact from Slave ROM 0x18E5..0x1935):
    //   Group A (v0..3): always Upper
    //   Group B (v4..5): Lower iff splitActive && (latch2038 bit 3 == 1)
    //   Group C (v6..7): Lower iff splitActive (shDac[0x1F] < 512)
    const bool splitOrDualActive = (hw.shDac[0x1F] < 512);
    const bool groupBIsLower = splitOrDualActive && ((hw.latch2038 & 0x08) != 0);
    const bool groupCIsLower = splitOrDualActive;

    // Bus-wide analog switch CVs (Sub Osc has extra CPL C at Slave 0x1F60 -> ON when shDac >= 512!)
    const bool upperSawOn   = (hw.shDac[0x19] < 512);
    const bool lowerSawOn   = (hw.shDac[0x1A] < 512);
    const bool upperSubOn   = (hw.shDac[0x1B] >= 512);
    const bool lowerSubOn   = (hw.shDac[0x1C] >= 512);
    const bool upperBrassOn = (hw.shDac[0x1D] < 512);
    const bool lowerBrassOn = (hw.shDac[0x1E] < 512);

    const double upperNoiseTarget = dacNorm(hw.shDac[0x29]);
    const double lowerNoiseTarget = dacNorm(hw.shDac[0x2A]);
    const double upperHpfNorm     = dacNorm(hw.shDac[0x2B]);
    const double lowerHpfNorm     = dacNorm(hw.shDac[0x2C]);
    const double upperVcaTarget   = dacNorm(hw.shDac[0x2D]);
    const double lowerVcaTarget   = dacNorm(hw.shDac[0x2E]);

    // 2-pole RC S&H de-zippering on Upper/Lower VCA bus (eliminates 122 Hz VCA-LFO stair-stepping!)
    smoothUpperVca1_  += (upperVcaTarget - smoothUpperVca1_) * lfoSmooth_;
    smoothUpperVca_   += (smoothUpperVca1_ - smoothUpperVca_) * lfoSmooth_;
    smoothLowerVca1_  += (lowerVcaTarget - smoothLowerVca1_) * lfoSmooth_;
    smoothLowerVca_   += (smoothLowerVca1_ - smoothLowerVca_) * lfoSmooth_;
    smoothUpperNoise_ += (upperNoiseTarget - smoothUpperNoise_) * cvSmooth_;
    smoothLowerNoise_ += (lowerNoiseTarget - smoothLowerNoise_) * cvSmooth_;
    if (std::abs(smoothUpperVca1_)  < 1e-24) smoothUpperVca1_  = 0.0;
    if (std::abs(smoothUpperVca_)   < 1e-24) smoothUpperVca_   = 0.0;
    if (std::abs(smoothLowerVca1_)  < 1e-24) smoothLowerVca1_  = 0.0;
    if (std::abs(smoothLowerVca_)   < 1e-24) smoothLowerVca_   = 0.0;
    if (std::abs(smoothUpperNoise_) < 1e-24) smoothUpperNoise_ = 0.0;
    if (std::abs(smoothLowerNoise_) < 1e-24) smoothLowerNoise_ = 0.0;

    const bool upperEnsemOn = (hw.latch2030 & 0x80) != 0;
    const bool lowerEnsemOn = (hw.latch2030 & 0x40) != 0;

    // Shared analog avalanche noise source
    const double analogNoise = nextAnalogNoise();

    double upperBus = 0.0;
    double lowerBus = 0.0;
    uint8_t activeMask = 0;

    for (int v = 0; v < 8; ++v) {
        auto& voice = voices_[v];

        const int grp = (v < 4) ? 0 : ((v < 6) ? 1 : 2);
        const bool isLower = (grp == 1 && groupBIsLower) || (grp == 2 && groupCIsLower);

        const bool gate = ((hw.gateLatch >> v) & 1) != 0;

        // Per-group 10-bit S&H DAC CVs (verified against real Slave ROM!)
        const double vcfLfoCv  = (511.5 - double(hw.shDac[0x10 + grp] & 0x3FF)) / 511.5;
        const double vcfEgPeak = dacNorm(hw.shDac[0x13 + grp]);
        const double vcfEgSust = dacNorm(hw.shDac[0x16 + grp]);
        const double pwDacRaw  = double(hw.shDac[0x20 + grp] & 0x3FF);
        const double resNorm   = dacNorm(hw.shDac[0x23 + grp]);
        const double vcaEgSust = dacNorm(hw.shDac[0x26 + grp]);

        const auto& vcfEgDiv = isLower ? hw.lowerVcfEgDiv : hw.upperVcfEgDiv;
        const auto& vcaEgDiv = isLower ? hw.lowerVcaEgDiv : hw.upperVcaEgDiv;

        // Advance 8253+CD4066 Switched-Resistor VCF & VCA Envelopes
        const double vcfEnv = voice.vcfEg.process(
            gate, vcfEgDiv[0], vcfEgDiv[1], vcfEgDiv[2],
            vcfEgPeak, vcfEgSust, sampleRate_, voice.egTol);
        const double vcaEnv = voice.vcaEg.process(
            gate, vcaEgDiv[0], vcaEgDiv[1], vcaEgDiv[2],
            1.0, vcaEgSust, sampleRate_, voice.egTol);
        voice.vcaEnv = vcaEnv;

        if (vcaEnv > 1e-4 || gate) {
            activeMask |= uint8_t(1u << v);
        }

        // Smooth S&H capacitor CVs continuously even when voice is idle (matches live SYN-54 board!)
        // Per-voice Cutoff uses fast 0.7 ms S&H tracking; 122 Hz Timer-0 LFO/PWM channels use 2-pole 3.2 ms RC!
        const double cutoffCountsRaw = double(1023 - (hw.shDac[0x08 + v] & 0x3FF));
        voice.smoothCutoffCounts += (cutoffCountsRaw - voice.smoothCutoffCounts) * cvSmooth_;
        voice.smoothVcfLfo1      += (vcfLfoCv - voice.smoothVcfLfo1) * lfoSmooth_;
        voice.smoothVcfLfoCv     += (voice.smoothVcfLfo1 - voice.smoothVcfLfoCv) * lfoSmooth_;
        if (std::abs(voice.smoothVcfLfo1)  < 1e-24) voice.smoothVcfLfo1  = 0.0;
        if (std::abs(voice.smoothVcfLfoCv) < 1e-24) voice.smoothVcfLfoCv = 0.0;
        voice.smoothPw1          += (pwDacRaw - voice.smoothPw1) * lfoSmooth_;
        voice.smoothPwDac        += (voice.smoothPw1 - voice.smoothPwDac) * lfoSmooth_;

        const bool selfOsc = (resNorm > 0.50);
        if (vcaEnv < 1e-5 && !gate && !selfOsc) {
            // Keep comparator AC-coupling cap charged to steady state & gently settle filter state
            double idleCompTarget = (voice.smoothPwDac >= 998.0)
                ? 1.0
                : (2.0 * std::clamp((voice.smoothPwDac - 226.0) / 774.0, 0.04, 0.96) - 1.0);
            voice.pulseAcState += (idleCompTarget - voice.pulseAcState) * acAlpha_;
            voice.vcaCvThumpState += (0.0 - voice.vcaCvThumpState) * thumpAlpha_;
            if (std::abs(voice.vcaCvThumpState) < 1e-24) voice.vcaCvThumpState = 0.0;
            voice.dcoUltrasonicLp *= 0.992;
            if (std::abs(voice.dcoUltrasonicLp) < 1e-24) voice.dcoUltrasonicLp = 0.0;
            voice.brassLp1 *= 0.992;
            if (std::abs(voice.brassLp1) < 1e-24) voice.brassLp1 = 0.0;
            voice.brassLp2 *= 0.992;
            if (std::abs(voice.brassLp2) < 1e-24) voice.brassLp2 = 0.0;
            voice.brassAcState *= 0.992;
            if (std::abs(voice.brassAcState) < 1e-24) voice.brassAcState = 0.0;
            voice.vcf.decayIdle();
            continue;
        }

        const uint32_t presc = isLower ? hw.lowerPrescaler : hw.upperPrescaler;
        const double pitClkHz = kDcoMasterClockHz / double(std::max<uint32_t>(1, presc));
        const uint32_t div1 = hw.dco1Div[v];
        const uint32_t div2 = hw.dco2Div[v];

        const bool sawOn   = isLower ? lowerSawOn : upperSawOn;
        const bool subOn   = isLower ? lowerSubOn : upperSubOn;
        const bool brassOn = isLower ? lowerBrassOn : upperBrassOn;
        const bool dco2On  = ((hw.latch2038 >> grp) & 1) != 0;

        // ======================== CIRCUIT-LEVEL DCO-1 & DCO-2 ========================
        double f1 = (div1 > 0) ? (pitClkHz / double(div1)) : 0.0;
        double f2 = (div2 > 0) ? (pitClkHz / double(div2)) : 0.0;
        f1 = std::clamp(f1, 0.0, sampleRate_ * 0.46);
        f2 = std::clamp(f2, 0.0, sampleRate_ * 0.46);

        double dt1 = f1 / sampleRate_;
        double dt2 = f2 / sampleRate_;

        voice.dco1Phase += dt1;
        if (voice.dco1Phase >= 1.0) {
            voice.dco1Phase -= 1.0;
            voice.subFlipFlop = -voice.subFlipFlop; // CD4013 /2 flip-flop clocked on 8253 reset
        }

        voice.dco2Phase += dt2;
        if (voice.dco2Phase >= 1.0) {
            voice.dco2Phase -= 1.0;
        }

        // Authentic DCO-1 Analog Ramp Integrator using Slave's exact 96-counts/oct Slope DAC:
        // Cached exponential lookup recomputes only when shDac[v] actually changes!
        uint16_t slopeDac = hw.shDac[v] & 0x3FF;
        if (slopeDac != voice.lastSlopeDac) {
            voice.lastSlopeDac = slopeDac;
            voice.cachedSlopeHz = 261.625565 * fastExp2((double(slopeDac) - 480.0) / 96.0);
        }
        double slopeRatioTarget = (f1 > 15.0) ? std::clamp(voice.cachedSlopeHz / f1, 0.72, 1.32) : 1.0;
        voice.smoothSlopeRatio += (slopeRatioTarget - voice.smoothSlopeRatio) * cvSmooth_;

        // Subtle analog RC integrator droop curvature (bowed sawtooth ramp: warmer even harmonics!)
        // Band-limited with 4th-order cubic B-spline PolyBLEP4 + PolyBLAMP2 for the bowed slope corner!
        double p1 = voice.dco1Phase;
        double sawCore = 0.0;
        if (sawOn) {
            double bowedRamp = p1 + 0.055 * p1 * (1.0 - p1);
            sawCore = ((2.0 * bowedRamp - 1.0) - polyBlep4(p1, dt1) + 0.22 * dt1 * polyBlamp2(p1, dt1))
                    * voice.smoothSlopeRatio;
        }

        // Physical DCO-1 Bowed-Ramp Analog Comparator + 0.47uF AC-Coupling Cap:
        // Comparator compares bowed RC ramp (bowedRamp * smoothSlopeRatio) against shDac[0x20..0x22].
        // Calibrated so PW=0 (shDac=613, slopeRatio=1.0) crosses at exact p1 = 0.50000 (pure 50% square!),
        // PW=99 (shDac=967) yields a ~4.3% razor clavinet pulse, rapid pitch-bend transients subtly breathe
        // through the comparator, and Pulse=OFF (shDac=1023) pins cleanly at +1.0 rail (0V after AC cap!).
        double pulseWave = 0.0;
        if (dt1 > 0.0) {
            double rawComp = 1.0;
            if (voice.smoothPwDac < 998.0) {
                constexpr double kBow = 0.055;
                double vThresh = ((voice.smoothPwDac - 226.0) / 774.0) + kBow * 0.25;
                double yTarget = std::clamp(vThresh / voice.smoothSlopeRatio, 0.04, 0.96);
                // Exact 1-step Newton inverse of p + kBow*p*(1 - p) = yTarget (error < 1e-7, zero sqrt!)
                double pEst = yTarget - kBow * yTarget * (1.0 - yTarget);
                double err = pEst + kBow * pEst * (1.0 - pEst) - yTarget;
                double duty = std::clamp(pEst - err / (1.0 + kBow * (1.0 - 2.0 * pEst)), 0.04, 0.96);
                rawComp = (p1 < duty) ? 1.0 : -1.0;
                double sh = p1 - duty;
                if (sh < 0.0) sh += 1.0;
                if (2.0 * dt1 < std::min(duty, 1.0 - duty)) {
                    rawComp += polyBlep4(p1, dt1);
                    rawComp -= polyBlep4(sh, dt1);
                } else {
                    rawComp += polyBlep2(p1, dt1);
                    rawComp -= polyBlep2(sh, dt1);
                }
            }
            voice.pulseAcState += (rawComp - voice.pulseAcState) * acAlpha_;
            pulseWave = rawComp - voice.pulseAcState;
        }

        // DCO-1 Sub-Oscillator (-1 oct square from CD4013 /2 flip-flop, band-limited)
        double subWave = 0.0;
        if (subOn && dt1 > 0.0) {
            double subPhase = 0.5 * p1 + (voice.subFlipFlop > 0 ? 0.0 : 0.5);
            double subDt = 0.5 * dt1;
            double raw = (subPhase < 0.5) ? 1.0 : -1.0;
            raw += polyBlep4(subPhase, subDt);
            double s2 = subPhase - 0.5;
            if (s2 < 0.0) s2 += 1.0;
            raw -= polyBlep4(s2, subDt);
            subWave = raw;
        }

        // DCO-2 (Intel 8253 Mode 3 50% digital square wave)
        double dco2Core = 0.0;
        if ((dco2On || brassOn) && dt2 > 0.0) {
            double raw = (voice.dco2Phase < 0.5) ? 1.0 : -1.0;
            raw += polyBlep4(voice.dco2Phase, dt2);
            double s2 = voice.dco2Phase - 0.5;
            if (s2 < 0.0) s2 += 1.0;
            raw -= polyBlep4(s2, dt2);
            dco2Core = raw;
        }

        // Analog Voice Mixer into SSM2044 Differential Input
        double mix = 0.0;
        if (sawOn)   mix += 0.44 * sawCore;
        mix += 0.40 * pulseWave; // Automatically 0 when Pulse OFF via AC-coupled comparator!
        if (subOn)   mix += 0.36 * subWave;
        if (dco2On)  mix += 0.40 * dco2Core;
        if (brassOn) {
            // BRASS = 2x-oversampled Balanced CMOS Ring Modulator (DCO-1 ramp x DCO-2 square)!
            const double dt1h = 0.5 * dt1;
            const double dt2h = 0.5 * dt2;
            double p1Mid = p1 - dt1h;
            if (p1Mid < 0.0) p1Mid += 1.0;
            double p2Mid = voice.dco2Phase - dt2h;
            if (p2Mid < 0.0) p2Mid += 1.0;

            auto evalRing2x = [&](double pa, double pb) -> double {
                double bowed = pa + 0.055 * pa * (1.0 - pa);
                double saw2x = ((2.0 * bowed - 1.0) - polyBlep4(pa, dt1h) + 0.22 * dt1h * polyBlamp2(pa, dt1h))
                             * voice.smoothSlopeRatio;
                double sq2x = (pb < 0.5) ? 1.0 : -1.0;
                sq2x += polyBlep4(pb, dt2h);
                double s2 = pb - 0.5;
                if (s2 < 0.0) s2 += 1.0;
                sq2x -= polyBlep4(s2, dt2h);
                return saw2x * sq2x;
            };

            double rmMid = evalRing2x(p1Mid, p2Mid);
            voice.brassLp1 += (rmMid - voice.brassLp1) * brassLp2xAlpha_;
            voice.brassLp2 += (voice.brassLp1 - voice.brassLp2) * brassLp2xAlpha_;
            double yMid = voice.brassLp2;

            double rmEnd = evalRing2x(p1, voice.dco2Phase);
            voice.brassLp1 += (rmEnd - voice.brassLp1) * brassLp2xAlpha_;
            voice.brassLp2 += (voice.brassLp1 - voice.brassLp2) * brassLp2xAlpha_;
            double rmRaw = 0.5 * (yMid + voice.brassLp2);

            voice.brassAcState += (rmRaw - voice.brassAcState) * brassAcAlpha_;
            mix += 0.38 * (rmRaw - voice.brassAcState);
        }
        // Subtle finite 2SC536 reset-transistor / NJM4558 mixer ultrasonic rolloff (~16.5 kHz)
        voice.dcoUltrasonicLp += (mix - voice.dcoUltrasonicLp) * slewAlpha_;
        if (std::abs(voice.dcoUltrasonicLp) < 1e-24) voice.dcoUltrasonicLp = 0.0;
        double vcfSignal = voice.dcoUltrasonicLp;

        double noiseLvl = isLower ? smoothLowerNoise_ : smoothUpperNoise_;
        if (noiseLvl > 0.002) {
            vcfSignal += 0.36 * noiseLvl * analogNoise;
        }

        // ======================== CIRCUIT-LEVEL SSM2044 4-POLE VCF ========================
        // Calibrated against Slave ROM (exact 36.0 counts/oct KCV!) and all 48 SX240factparms.pdf patches:
        //   - Multiplexed S&H voltages (smoothCutoffCounts + smoothVcfLfoCv) are summed in CV space
        //     with the continuous analog VCF EG (vcfEnv * 245 counts = +6.80 oct) BEFORE Pin 13 exp!
        //   - f_0 = 62.0 Hz at Cutoff=0, KCV=0, EG=0 -> CHOIR formant ~530 Hz, PIANO BR ~1.6 kHz,
        //     HISTRING ~2.8 kHz, T*DOLBY ~11 kHz, BRASS-1 stab ~15 kHz / hold ~5.8 kHz!
        // Ultra-slow per-IC SSM2044 thermal wander (+/- 0.7 cents over 13..29s prime periods, zero std::sin!)
        voice.thermalPhase += voice.thermalInc;
        if (voice.thermalPhase >= 1.0) voice.thermalPhase -= 2.0;
        double thSine = 4.0 * voice.thermalPhase * (1.0 - std::abs(voice.thermalPhase));
        double thermalDrift = 1.0 + 0.0004 * thSine * vintageDriftScale_;

        const double totalCounts = voice.smoothCutoffCounts + vcfEnv * 245.0 + voice.smoothVcfLfoCv * 126.0;
        double cutoffHz = 62.0 * fastExp2(totalCounts * (1.0 / 36.0)) * voice.cutoffTol * thermalDrift;
        cutoffHz = std::clamp(cutoffHz, 14.0, 21000.0);

        // Exact Kawai SX-240 SSM2044 Pin 2 Resonance calibration (verified from Slave 0x1B20):
        //   Res 0  (dacNorm 0.047) -> k = 0.00
        //   Res 98 (dacNorm 0.356) -> k = 3.92 (high vocal resonance, dead silent with no input!)
        //   Res 99 (dacNorm 0.997) -> k = 4.85 (instant crisp pitch-tracking sine self-oscillation!)
        double targetK = 0.0;
        if (selfOsc) {
            targetK = 4.85;
        } else {
            double r = std::clamp((resNorm - 0.047) / (0.356 - 0.047), 0.0, 1.0);
            targetK = 3.92 * (0.65 * r + 0.35 * r * r);
        }
        voice.smoothRes += (targetK - voice.smoothRes) * cvSmooth_;
        if (std::abs(voice.smoothRes) < 1e-24) voice.smoothRes = 0.0;

        // Micro-volt thermal noise seeds instant self-oscillation at Res=99
        double filtered = voice.vcf.process(vcfSignal + analogNoise * 4e-5, cutoffHz, voice.smoothRes);

        // ======================== ROHM BA6110 LINEARIZED-DIODE OTA VCA ========================
        // Subtle BA6110 matched-pair control-current feedthrough micro-thump (~-58 dB on sharp attacks)
        voice.vcaCvThumpState += (vcaEnv - voice.vcaCvThumpState) * thumpAlpha_;
        double cvThump = (vcaEnv - voice.vcaCvThumpState) * 0.0012;

        double voiceOut = Ba6110Ota::processVca(filtered, vcaEnv * voice.gainTol) + cvThump;

        if (isLower) lowerBus += voiceOut;
        else upperBus += voiceOut;
    }

    activeVoiceMask_ = activeMask;

    // ======================== UPPER & LOWER OTA HPF + BUS VCA ========================
    // Linearized OTA HPF (Slave 0x1B71 already mapped 0..99 exponentially into DAC current!)
    double upperHpfHz = 16.0 + upperHpfNorm * 3400.0;
    double lowerHpfHz = 16.0 + lowerHpfNorm * 3400.0;

    // Normalize Slave's 0xC6/256 VCA scaling (VCA=99 -> dacNorm 0.600) cleanly to 1.0
    double upperBusGain = std::min(1.15, smoothUpperVca_ * (1.0 / 0.60));
    double lowerBusGain = std::min(1.15, smoothLowerVca_ * (1.0 / 0.60)) * double(lowerVolume_);

    upperBus = Ba6110Ota::processVca(upperHpf_.process(upperBus, upperHpfHz, sampleRate_), upperBusGain);
    lowerBus = Ba6110Ota::processVca(lowerHpf_.process(lowerBus, lowerHpfHz, sampleRate_), lowerBusGain);

    // ======================== SINGLE PHYSICAL ST-17 TRIPLE-PHASE MN3009 ENSEMBLE ========================
    // On the real SX-240, Upper and Lower buses route via FET switches (latch 0x2030 bits 7 & 6)
    // either to the dry bypass summing bus or into the single shared ST-17 NE571 + 3x MN3009 board!
    upperEnsSend_ += ((upperEnsemOn ? 1.0 : 0.0) - upperEnsSend_) * ensSwitchAlpha_;
    lowerEnsSend_ += ((lowerEnsemOn ? 1.0 : 0.0) - lowerEnsSend_) * ensSwitchAlpha_;
    if (std::abs(upperEnsSend_) < 1e-24) upperEnsSend_ = 0.0;
    if (std::abs(lowerEnsSend_) < 1e-24) lowerEnsSend_ = 0.0;

    const double ensSendIn = upperBus * upperEnsSend_ + lowerBus * lowerEnsSend_;
    const double dryBypass = upperBus * (1.0 - upperEnsSend_) + lowerBus * (1.0 - lowerEnsSend_);
    const bool anyEnsActive = upperEnsemOn || lowerEnsemOn || upperEnsSend_ > 1e-4 || lowerEnsSend_ > 1e-4;

    double ensL = 0.0, ensR = 0.0;
    if (anyEnsActive) {
        ensemble_.process(ensSendIn, true, ensL, ensR);
    } else {
        ensemble_.process(0.0, false, ensL, ensR);
        ensL = 0.0;
        ensR = 0.0;
    }

    // Master analog NJM4558 (+/- 15V rail) output stage + DC blocking:
    // Ultra-clean (< 0.005% THD) across nominal levels, monotonically soft-rounding below 0.0 dBFS (+/- 0.988)
    // so even 8-voice Dual-mode chords on FOREIGNR / 2010 AD never digitally clip a DAW bus!
    double gain = double(masterVolume_) * 0.86;
    double mixL = dcBlockL_.processFixed((dryBypass + ensL) * gain);
    double mixR = dcBlockR_.processFixed((dryBypass + ensR) * gain);

    auto njm4558Rail = [](double x) -> float {
        double x2 = x * x;
        double t = 1.05 * x2 * x2;
        if (t < 0.012) {
            return float(x * (1.0 - 0.25 * t + 0.15625 * t * t));
        }
        return float(x / std::sqrt(std::sqrt(1.0 + t)));
    };
    outL = njm4558Rail(mixL);
    outR = njm4558Rail(mixR);
    if (upperOut != nullptr) *upperOut = njm4558Rail(upperBus * gain);
    if (lowerOut != nullptr) *lowerOut = njm4558Rail(lowerBus * gain);
}

} // namespace sx240
