#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace sx240 {

// Component-level replication of the Kawai SX-240 ST-17 Triple-Phase Analog Ensemble Board:
// - 3x Matsushita MN3009 256-stage Bucket-Brigade Device (BBD) delay lines
// - NE571 analog compander (2:1 compression pre-BBD, 1:2 expansion post-BBD)
// - Dual 3-phase (0 / 120 / 240 deg) LFO clock modulation:
//     Slow sweep (~0.62 Hz) + Fast vibrato (~5.85 Hz)
// - Pre-emphasis / anti-aliasing & reconstruction low-pass filtering (~9 kHz)
// - Stereo phase-distributed wet output mixed cleanly with dry bus.
class BbdEnsemble {
public:
    void setSampleRate(double sr) {
        sampleRate_ = std::max(8000.0, sr);
        // Max delay ~12 ms -> allocate power-of-two ring buffer
        size_t minLen = size_t(sampleRate_ * 0.025) + 64;
        size_t sz = 256;
        while (sz < minLen) sz <<= 1;
        mask_ = sz - 1;
        for (auto& d : delayBuf_) d.assign(sz, 0.0f);
        writePos_ = 0;

        // 2-pole Butterworth-ish ~8.8 kHz BBD anti-alias & reconstruction filter coeff
        double fc = std::min(8800.0, sampleRate_ * 0.38);
        lpAlpha_ = 1.0 - std::exp(-2.0 * 3.14159265358979323846 * fc / sampleRate_);
        // NE571 envelope detector (~15 ms attack/release)
        envAlpha_ = 1.0 - std::exp(-1.0 / (0.015 * sampleRate_));
        reset();
    }

    void reset() {
        for (auto& d : delayBuf_) std::fill(d.begin(), d.end(), 0.0f);
        writePos_ = 0;
        preLp1_ = preLp2_ = 0.0;
        postLpL1_ = postLpL2_ = 0.0;
        postLpR1_ = postLpR2_ = 0.0;
        compEnv_ = 0.01;
        wetMix_ = 0.0;
        slowPhase_ = 0.0;
        fastPhase_ = 0.0;
    }

    inline void process(double dryIn, bool enabled, double& outL, double& outR) {
        // Clickless relay/FET switch transition (~8 ms)
        double targetMix = enabled ? 1.0 : 0.0;
        wetMix_ += (targetMix - wetMix_) * (1.0 / (0.008 * sampleRate_));

        // Always advance LFOs (free-running analog op-amp oscillators on ST-17 board)
        constexpr double kTwoPi = 6.28318530717958647692;
        slowPhase_ += kTwoPi * 0.62 / sampleRate_;
        if (slowPhase_ >= kTwoPi) slowPhase_ -= kTwoPi;
        fastPhase_ += kTwoPi * 5.85 / sampleRate_;
        if (fastPhase_ >= kTwoPi) fastPhase_ -= kTwoPi;

        if (wetMix_ < 1e-5 && !enabled) {
            outL = dryIn;
            outR = dryIn;
            return;
        }

        // NE571 2:1 Compressor + Pre-BBD 2-pole anti-aliasing filter
        double absIn = std::abs(dryIn);
        compEnv_ += (absIn - compEnv_) * envAlpha_;
        double env = std::max(0.015, compEnv_);
        double compGain = 1.0 / std::sqrt(env * 2.5);
        compGain = std::clamp(compGain, 0.35, 3.0);
        double compIn = std::tanh(dryIn * compGain * 0.75) * (1.0 / 0.75);

        preLp1_ += (compIn - preLp1_) * lpAlpha_;
        preLp2_ += (preLp1_ - preLp2_) * lpAlpha_;

        float sampleToWrite = float(preLp2_);
        for (int i = 0; i < 3; ++i) {
            delayBuf_[i][writePos_] = sampleToWrite;
        }

        // Read 3x MN3009 BBD lines modulated at 0, 120, 240 degrees
        // Center delay ~3.4 ms, slow depth ~1.4 ms, fast vibrato depth ~0.26 ms
        double taps[3];
        constexpr double kPhaseOffsets[3] = { 0.0, 2.0943951023931953, 4.1887902047863905 };
        for (int i = 0; i < 3; ++i) {
            double mod = 0.0034
                       + 0.00145 * std::sin(slowPhase_ + kPhaseOffsets[i])
                       + 0.00024 * std::sin(fastPhase_ + kPhaseOffsets[i]);
            double delaySamples = std::clamp(mod * sampleRate_, 2.0, double(mask_ - 4));
            taps[i] = readCubic(i, delaySamples);
        }

        writePos_ = (writePos_ + 1) & mask_;

        // Distribute the 3 MN3009 phases across stereo field + NE571 1:2 expansion + reconstruction LPF
        double rawWetL = (0.72 * taps[0] + 0.50 * taps[1] + 0.22 * taps[2]) * 0.75;
        double rawWetR = (0.22 * taps[0] + 0.50 * taps[1] + 0.72 * taps[2]) * 0.75;

        double expandGain = 1.0 / compGain;
        double expL = rawWetL * expandGain;
        double expR = rawWetR * expandGain;

        postLpL1_ += (expL - postLpL1_) * lpAlpha_;
        postLpL2_ += (postLpL1_ - postLpL2_) * lpAlpha_;
        postLpR1_ += (expR - postLpR1_) * lpAlpha_;
        postLpR2_ += (postLpR1_ - postLpR2_) * lpAlpha_;

        // Authentic Kawai SX-240 dry/wet blend: rich, wide, lush ensemble!
        double dryGain = 1.0 - 0.35 * wetMix_;
        double wetGain = 0.78 * wetMix_;
        outL = dryIn * dryGain + postLpL2_ * wetGain;
        outR = dryIn * dryGain + postLpR2_ * wetGain;
    }

private:
    inline double readCubic(int line, double delaySamples) const {
        double pos = double(writePos_) - delaySamples;
        while (pos < 0.0) pos += double(mask_ + 1);
        size_t i1 = size_t(pos) & mask_;
        double frac = pos - std::floor(pos);
        size_t i0 = (i1 - 1) & mask_;
        size_t i2 = (i1 + 1) & mask_;
        size_t i3 = (i1 + 2) & mask_;
        const auto& b = delayBuf_[line];
        double y0 = b[i0], y1 = b[i1], y2 = b[i2], y3 = b[i3];
        double a0 = y3 - y2 - y0 + y1;
        double a1 = y0 - y1 - a0;
        double a2 = y2 - y0;
        double a3 = y1;
        return ((a0 * frac + a1) * frac + a2) * frac + a3;
    }

    double sampleRate_ = 48000.0;
    size_t mask_ = 1023;
    std::array<std::vector<float>, 3> delayBuf_{};
    size_t writePos_ = 0;

    double lpAlpha_ = 0.5;
    double envAlpha_ = 0.001;
    double preLp1_ = 0.0, preLp2_ = 0.0;
    double postLpL1_ = 0.0, postLpL2_ = 0.0;
    double postLpR1_ = 0.0, postLpR2_ = 0.0;
    double compEnv_ = 0.01;
    double wetMix_ = 0.0;
    double slowPhase_ = 0.0;
    double fastPhase_ = 0.0;
};

} // namespace sx240
