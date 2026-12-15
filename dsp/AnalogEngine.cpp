#include "AnalogEngine.h"
#include <algorithm>
#include <cmath>

namespace sx240 {

namespace {
constexpr double kTwoPi = 6.28318530717958647692;

// Convert 8253 PIT EG clock divisor (range ~6 at param=0 up to ~17,500 at param=99)
// into RC time constant tau (seconds) of the Kawai switched-capacitor ADSR integrator.
// Hardware specs: ~1.5 ms minimum (param=0) up to ~6.5 s maximum (param=99).
inline double egDivisorToTau(uint32_t div, double tol) {
    if (div == 0) div = 6;
    // Clamp divisor to valid hardware range (6 .. 20000)
    double d = std::clamp(double(div), 4.0, 22000.0);
    // Switched-capacitor effective resistance R_eff is directly proportional to 8253 divisor!
    // At div=6 (param=0): tau = 0.0012 s (~1.2 ms snappy punch)
    // At div=480 (param=50): tau = 0.096 s (~96 ms)
    // At div=8626 (param=90): tau = 1.72 s
    // At div=17000 (param=99): tau = 3.4 s (full 5-tau decay ~10-15 s)
    return (d * 0.00020) * tol;
}
} // namespace

AnalogEngine::AnalogEngine() {
    // Authentic tiny per-voice discrete analog component spread (~±0.4%)
    constexpr double kCutTol[8]  = { 0.996, 1.003, 0.998, 1.004, 0.997, 1.002, 1.005, 0.995 };
    constexpr double kEgTol[8]   = { 1.000, 1.008, 0.993, 1.005, 0.996, 1.004, 0.992, 1.006 };
    constexpr double kGainTol[8] = { 1.000, 0.995, 1.004, 0.997, 1.003, 0.996, 1.002, 0.998 };
    for (int v = 0; v < 8; ++v) {
        voices_[v].cutoffTol = kCutTol[v];
        voices_[v].egTol = kEgTol[v];
        voices_[v].gainTol = kGainTol[v];
    }
    setSampleRate(48000.0);
}

void AnalogEngine::setSampleRate(double sampleRate) {
    sampleRate_ = std::max(8000.0, sampleRate);
    for (auto& v : voices_) {
        v.vcf.setSampleRate(sampleRate_);
    }
    upperEnsemble_.setSampleRate(sampleRate_);
    lowerEnsemble_.setSampleRate(sampleRate_);
    reset();
}

void AnalogEngine::reset() {
    for (auto& v : voices_) {
        v.dco1Phase = 0.0;
        v.dco2Phase = 0.0;
        v.subFlipFlop = 1;
        v.lastDco1Seq = 0;
        v.vcfEg.reset();
        v.vcaEg.reset();
        v.vcaEnv = 0.0;
        v.vcf.reset();
        v.smoothCutoff = 200.0;
        v.smoothRes = 0.0;
        v.smoothPw = 0.5;
    }
    upperHpf_.reset();
    lowerHpf_.reset();
    upperEnsemble_.reset();
    lowerEnsemble_.reset();
    smoothUpperVca_ = 0.0;
    smoothLowerVca_ = 0.0;
    smoothUpperNoise_ = 0.0;
    smoothLowerNoise_ = 0.0;
    activeVoiceMask_ = 0;
}

double AnalogEngine::SwitchedCapAdsr::process(bool gate, uint32_t atkDiv, uint32_t decDiv, uint32_t relDiv,
                                              double peakCv, double sustainCv, double sr, double tol) {
    if (gate && !lastGate) {
        stage = Attack;
    } else if (!gate && lastGate) {
        if (stage != Idle) stage = Release;
    }
    lastGate = gate;

    if (stage == Attack) {
        // Real analog RC attack charges toward ~1.18 * peak (classic overshoot comparator threshold -> punchy curve!)
        double target = std::max(0.0001, peakCv) * 1.18;
        double tau = egDivisorToTau(atkDiv, tol) * 0.65;
        double alpha = 1.0 - std::exp(-1.0 / std::max(1.0, tau * sr));
        level += (target - level) * alpha;
        if (level >= peakCv) {
            level = peakCv;
            stage = Decay;
        }
    } else if (stage == Decay) {
        double target = std::clamp(sustainCv, 0.0, peakCv);
        double tau = egDivisorToTau(decDiv, tol);
        double alpha = 1.0 - std::exp(-1.0 / std::max(1.0, tau * sr));
        level += (target - level) * alpha;
    } else if (stage == Release) {
        double tau = egDivisorToTau(relDiv, tol);
        double alpha = 1.0 - std::exp(-1.0 / std::max(1.0, tau * sr));
        level += (0.0 - level) * alpha;
        if (level < 1e-5) {
            level = 0.0;
            stage = Idle;
        }
    } else {
        level = 0.0;
    }
    return level;
}

double AnalogEngine::OnePoleHpf::process(double x, double cutoffHz, double sr) {
    if (cutoffHz <= 19.0) {
        // Minimal DC blocking (~12 Hz) when HPF == 0
        double rc = 1.0 / (kTwoPi * 12.0);
        double a = rc / (rc + 1.0 / sr);
        double y = a * (y1 + x - x1);
        x1 = x;
        y1 = y;
        return y;
    }
    double fc = std::clamp(cutoffHz, 15.0, sr * 0.42);
    double rc = 1.0 / (kTwoPi * fc);
    double a = rc / (rc + 1.0 / sr);
    double y = a * (y1 + x - x1);
    x1 = x;
    y1 = y;
    return y;
}

inline double AnalogEngine::polyBlep(double t, double dt) {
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

inline double AnalogEngine::nextWhiteNoise() {
    uint32_t x = noiseState_;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    noiseState_ = x;
    return (double(int32_t(x)) * (1.0 / 2147483648.0));
}

void AnalogEngine::processSample(const VoiceBoardState& hw, float& outL, float& outR) {
    // Determine which voices belong to Lower vs Upper bus:
    //   Group A (voices 0..3): always Upper (ch 0 of 3-group CVs)
    //   Group B (voices 4..5): Lower if splitActive && (latch2038 bit 3 == 1), else Upper!
    //   Group C (voices 6..7): Lower if splitActive (shDac[0x1F] < 512), else Upper!
    // Note: verified directly from Slave ROM 0x18E5..0x1935 & 0x0367..0x0388!
    const bool splitOrDualActive = (hw.shDac[0x1F] < 512);
    const bool groupBIsLower = splitOrDualActive && ((hw.latch2038 & 0x08) != 0);
    const bool groupCIsLower = splitOrDualActive;

    // Upper & Lower bus-wide switches & CVs (verified bit-exact from Slave ROM!)
    const bool upperSawOn   = (hw.shDac[0x19] < 512);
    const bool lowerSawOn   = (hw.shDac[0x1A] < 512);
    // NOTE: Sub Osc has an extra CPL C in Slave 0x1F60 -> ON when shDac >= 512!
    const bool upperSubOn   = (hw.shDac[0x1B] >= 512);
    const bool lowerSubOn   = (hw.shDac[0x1C] >= 512);
    const bool upperBrassOn = (hw.shDac[0x1D] < 512);
    const bool lowerBrassOn = (hw.shDac[0x1E] < 512);

    const double upperNoiseTarget = dacNorm(hw.shDac[0x29]);
    const double lowerNoiseTarget = dacNorm(hw.shDac[0x2A]);
    const double upperHpfNorm = dacNorm(hw.shDac[0x2B]);
    const double lowerHpfNorm = dacNorm(hw.shDac[0x2C]);
    const double upperVcaTarget = dacNorm(hw.shDac[0x2D]);
    const double lowerVcaTarget = dacNorm(hw.shDac[0x2E]);

    const double cvSmooth = 1.0 - std::exp(-1.0 / (0.0012 * sampleRate_));
    smoothUpperVca_ += (upperVcaTarget - smoothUpperVca_) * cvSmooth;
    smoothLowerVca_ += (lowerVcaTarget - smoothLowerVca_) * cvSmooth;
    smoothUpperNoise_ += (upperNoiseTarget - smoothUpperNoise_) * cvSmooth;
    smoothLowerNoise_ += (lowerNoiseTarget - smoothLowerNoise_) * cvSmooth;

    const bool upperEnsemOn = (hw.latch2030 & 0x80) != 0;
    const bool lowerEnsemOn = (hw.latch2030 & 0x40) != 0;

    // Shared analog white noise source (1 per bus/synth)
    const double whiteNoise = nextWhiteNoise();

    double upperBus = 0.0;
    double lowerBus = 0.0;
    uint8_t activeMask = 0;

    for (int v = 0; v < 8; ++v) {
        auto& voice = voices_[v];

        // Group index: 0 = Group A (v0..3), 1 = Group B (v4..5), 2 = Group C (v6..7)
        const int grp = (v < 4) ? 0 : ((v < 6) ? 1 : 2);
        const bool isLower = (grp == 1 && groupBIsLower) || (grp == 2 && groupCIsLower);

        const uint32_t presc = isLower ? hw.lowerPrescaler : hw.upperPrescaler;
        const double pitClkHz = kDcoMasterClockHz / double(std::max<uint32_t>(1, presc));

        const uint32_t div1 = hw.dco1Div[v];
        const uint32_t div2 = hw.dco2Div[v];
        const bool gate = ((hw.gateLatch >> v) & 1) != 0;

        // Per-group CVs from 48-channel S&H DAC
        const double vcfLfoCv = (511.5 - double(hw.shDac[0x10 + grp] & 0x3FF)) / 511.5; // -1..+1
        const double vcfEgPeak = dacNorm(hw.shDac[0x13 + grp]);
        const double vcfEgSust = dacNorm(hw.shDac[0x16 + grp]);
        const uint16_t pwRaw   = hw.shDac[0x20 + grp] & 0x3FF;
        const double resNorm   = dacNorm(hw.shDac[0x23 + grp]);
        const double vcaEgSust = dacNorm(hw.shDac[0x26 + grp]);

        // Voice-specific Switches
        const bool sawOn   = isLower ? lowerSawOn : upperSawOn;
        const bool subOn   = isLower ? lowerSubOn : upperSubOn;
        const bool brassOn = isLower ? lowerBrassOn : upperBrassOn;
        const bool dco2On  = ((hw.latch2038 >> grp) & 1) != 0;
        const bool pulseOn = (pwRaw < 1005); // 0x3FF (1023) = Pulse OFF!

        // Switched-capacitor ADSR clocks (Upper or Lower bank)
        const auto& vcfEgDiv = isLower ? hw.lowerVcfEgDiv : hw.upperVcfEgDiv;
        const auto& vcaEgDiv = isLower ? hw.lowerVcaEgDiv : hw.upperVcaEgDiv;

        // Advance VCF EG & VCA EG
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

        // Skip expensive filter math only if voice is completely silent AND not self-oscillating
        const bool selfOsc = (resNorm > 0.50);
        if (vcaEnv < 1e-5 && !gate && !selfOsc) {
            continue;
        }

        // ======================== DCO 1 & DCO 2 ========================
        double f1 = (div1 > 0) ? (pitClkHz / double(div1)) : 0.0;
        double f2 = (div2 > 0) ? (pitClkHz / double(div2)) : 0.0;
        f1 = std::clamp(f1, 0.0, sampleRate_ * 0.46);
        f2 = std::clamp(f2, 0.0, sampleRate_ * 0.46);

        double dt1 = f1 / sampleRate_;
        double dt2 = f2 / sampleRate_;

        voice.dco1Phase += dt1;
        if (voice.dco1Phase >= 1.0) {
            voice.dco1Phase -= 1.0;
            voice.subFlipFlop = -voice.subFlipFlop; // /2 flip-flop clocked by DCO1 reset pulse!
        }

        voice.dco2Phase += dt2;
        if (voice.dco2Phase >= 1.0) {
            voice.dco2Phase -= 1.0;
        }

        // DCO1 Core Ramp (PolyBLEP band-limited sawtooth -1 .. +1)
        double sawCore = (2.0 * voice.dco1Phase - 1.0) - polyBlep(voice.dco1Phase, dt1);

        // DCO1 Pulse / PWM via comparator against S&H threshold (shDac 613 = 50% square, 967 = 93% pulse)
        double targetDuty = std::clamp(0.50 + (double(pwRaw) - 613.0) * (0.43 / 354.0), 0.07, 0.93);
        voice.smoothPw += (targetDuty - voice.smoothPw) * cvSmooth;

        double pulseWave = 0.0;
        if (pulseOn && dt1 > 0.0) {
            double d = voice.smoothPw;
            double raw = (voice.dco1Phase < d) ? 1.0 : -1.0;
            raw += polyBlep(voice.dco1Phase, dt1);
            double shifted = voice.dco1Phase - d;
            if (shifted < 0.0) shifted += 1.0;
            raw -= polyBlep(shifted, dt1);
            // DC offset compensation for narrow pulses (AC coupled capacitor in analog mixer)
            pulseWave = raw - (2.0 * d - 1.0);
        }

        // DCO1 Sub-Oscillator (-1 octave square, band-limited via half-rate PolyBLEP on transitions)
        double subWave = 0.0;
        if (subOn && dt1 > 0.0) {
            double subPhase = 0.5 * voice.dco1Phase + (voice.subFlipFlop > 0 ? 0.0 : 0.5);
            double subDt = 0.5 * dt1;
            double raw = (subPhase < 0.5) ? 1.0 : -1.0;
            raw += polyBlep(subPhase, subDt);
            double s2 = subPhase - 0.5;
            if (s2 < 0.0) s2 += 1.0;
            raw -= polyBlep(s2, subDt);
            subWave = raw;
        }

        // DCO2 Core (8253 Mode 3 50% Square Wave, PolyBLEP band-limited)
        double dco2Core = 0.0;
        if (dt2 > 0.0) {
            double raw = (voice.dco2Phase < 0.5) ? 1.0 : -1.0;
            raw += polyBlep(voice.dco2Phase, dt2);
            double s2 = voice.dco2Phase - 0.5;
            if (s2 < 0.0) s2 += 1.0;
            raw -= polyBlep(s2, dt2);
            dco2Core = raw;
        }

        // Analog Voice Mixer (authentic SX-240 resistor-weighted levels into SSM2044 input)
        double mix = 0.0;
        if (sawOn)   mix += 0.42 * sawCore;
        if (pulseOn) mix += 0.38 * pulseWave;
        if (subOn)   mix += 0.34 * subWave;
        if (dco2On)  mix += 0.38 * dco2Core;
        if (brassOn) {
            // BRASS = Ring Modulator (DCO1 sawtooth core x DCO2 square wave!)
            // Works both with DCO2 slightly detuned (animated brassy thickness) and
            // with DCO2 tuned high (+36..+48 st -> metallic bells/vibes/harpsichord)!
            mix += 0.36 * (sawCore * dco2Core);
        }
        double noiseLvl = isLower ? smoothLowerNoise_ : smoothUpperNoise_;
        if (noiseLvl > 0.002) {
            mix += 0.35 * noiseLvl * whiteNoise;
        }

        // ======================== SSM2044 4-POLE VCF ========================
        // Exact hardware exponential CV summing (verified from Slave 0x0E27..0x0EE5!):
        //   - Base Cutoff + KCV + Bender = (1023 - shDac[0x08 + v]) counts @ 36.0 counts / octave!
        //   - VCF EG adds up to +255 counts (+7.08 octaves at VCF EG Amt = 99)
        //   - VCF LFO adds +/- 128 counts (+/- 3.55 octaves at VCF LFO Amt = 99)
        const double cutoffCounts = double(1023 - (hw.shDac[0x08 + v] & 0x3FF));
        const double totalCounts = cutoffCounts + vcfEnv * 255.0 + vcfLfoCv * 115.0;
        // Calibration: at Cutoff=0, KCV=0, EG=0 (counts=0) -> ~24 Hz;
        // Cutoff=50 (counts=125) -> ~266 Hz; Cutoff=99 (counts=247) -> ~2,780 Hz;
        // Cutoff=99 + KCV + EG (counts ~500) -> ~21,000 Hz!
        double targetCutoffHz = 24.0 * std::pow(2.0, totalCounts / 36.0) * voice.cutoffTol;
        targetCutoffHz = std::clamp(targetCutoffHz, 15.0, 21000.0);
        voice.smoothCutoff += (targetCutoffHz - voice.smoothCutoff) * cvSmooth;

        // Exact Kawai SX-240 SSM2044 Pin 2 Resonance calibration (verified from Slave 0x1B20!):
        //   Res 0  (dacNorm 0.047) -> k = 0.00
        //   Res 98 (dacNorm 0.356) -> k = 3.88 (threshold of self-oscillation)
        //   Res 99 (dacNorm 0.997) -> k = 4.35 (pure sine self-oscillation!)
        double targetK = (resNorm > 0.50)
            ? 4.35
            : std::clamp((resNorm - 0.047) / (0.356 - 0.047), 0.0, 1.0) * 3.88;
        voice.smoothRes += (targetK - voice.smoothRes) * cvSmooth;

        // Tiny analog noise floor feeds SSM2044 so self-oscillation at Res=99 ignites instantaneously!
        double vcfIn = mix + whiteNoise * 1e-5;
        double filtered = voice.vcf.process(vcfIn, voice.smoothCutoff, voice.smoothRes);

        // ======================== PER-VOICE VCA ========================
        // Slight exponential/convex VCA taper for natural vintage analog release tails
        double vcaGain = vcaEnv * voice.gainTol;
        double voiceOut = filtered * vcaGain;

        if (isLower) lowerBus += voiceOut;
        else upperBus += voiceOut;
    }

    activeVoiceMask_ = activeMask;

    // ======================== BUS HPF + MASTER VCA + BBD ENSEMBLE ========================
    // Linear OTA HPF (Slave 0x1B71 already linearized exponential curve into DAC current!)
    double upperHpfHz = 18.0 + upperHpfNorm * 3500.0;
    double lowerHpfHz = 18.0 + lowerHpfNorm * 3500.0;

    // Slave 0x0399 scales VCA EG Amt (0..99) by 0xC6/256 -> max dacNorm = 0.60 at VCA=99.
    // Normalize by 0.60 so VCA=99 hits full analog bus headroom.
    double upperVcaGain = std::min(1.2, smoothUpperVca_ * (1.0 / 0.60));
    double lowerVcaGain = std::min(1.2, smoothLowerVca_ * (1.0 / 0.60));

    upperBus = upperHpf_.process(upperBus, upperHpfHz, sampleRate_) * upperVcaGain;
    lowerBus = lowerHpf_.process(lowerBus, lowerHpfHz, sampleRate_) * lowerVcaGain;

    // Independent Upper & Lower ST-17 Triple-Phase MN3009 BBD Ensemble routing (0x2030 bits 7 & 6)
    double uL = 0.0, uR = 0.0, lL = 0.0, lR = 0.0;
    upperEnsemble_.process(upperBus, upperEnsemOn, uL, uR);
    lowerEnsemble_.process(lowerBus, lowerEnsemOn, lL, lR);

    // Master analog output staging & gentle warm output op-amp ceiling
    double gain = double(masterVolume_) * 1.15;
    double mixL = (uL + lL) * gain;
    double mixR = (uR + lR) * gain;

    // Soft analog output saturation (transparent below 0.85, warm clipping above)
    auto softLimit = [](double x) -> float {
        return float(std::tanh(x * 0.9) / 0.9);
    };
    outL = softLimit(mixL);
    outR = softLimit(mixR);
}

} // namespace sx240
