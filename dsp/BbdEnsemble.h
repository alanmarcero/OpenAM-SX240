#pragma once

#include "Ssm2044Filter.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace sx240 {

// Circuit-level replication of the Kawai SX-240 ST-17 Triple-Phase Analog Ensemble Board:
//   - Signetics NE571 Dual Compander (feedback 2:1 compressor + 3 independent per-line
//     feedforward 1:2 expanders) with 33 ms RC rectifier averaging (R_int = 10k, C_rect = 3.3uF)
//     and Pin 5 DC-bias idle floor.
//   - Adaptive oversampling (4x < 60 kHz, 2x < 120 kHz, 1x >= 120 kHz) for the 4-pole ~19 kHz
//     ST-17 anti-aliasing & reconstruction LPFs (I16, I9a/I10a/I11a) + continuous-time
//     boxcar-integrated MN3009 staircase readout.
//   - 3x Matsushita MN3009 BBDs (256 half-stages with 2-phase clock => delay = 128 / f_CP)
//     clocked by 3 discrete Q3/Q6 astable VCOs with closed-form logarithmic sweep law.
//   - Per-line base-rate I9b Sallen-Key HPF (49.495 Hz, Q = 0.6220) + 47 nF coupling HPF (28.456 Hz).
//   - Dual 3-phase CD4049BE ring LFOs (0 / 120 / 240 deg) at 0.6583 Hz & 6.582 Hz.
//   - Pure 100% wet ST-17 stereo output matrix (net -1 polarity inversion, unity RMS):
//       Left  = -(wB * B + wAC * C)
//       Right = -(wAC * A + wB * B)
class BbdEnsemble {
public:
    static constexpr int kStages = 128; // MN3009 256 half-stages with 2-phase clock => delay = 128 / f_CP

    BbdEnsemble() { resetNoiseSeeds(); }

    void setSampleRate(double sr) {
        sampleRate_ = std::max(8000.0, sr);
        osFactor_ = detail::oversampleFactor(sampleRate_);
        osSampleRate_ = sampleRate_ * double(osFactor_);
        hissAmp_ = 0.00031 * std::sqrt(osSampleRate_ / 48000.0);
        computeFilterCoeffs();
        reset();
    }

    void reset() {
        clearAudioState();
        resetNoiseSeeds();
        slowC_ = 1.0;
        slowS_ = 0.0;
        fastC_ = 1.0;
        fastS_ = 0.0;
        lfoNormCtr_ = 0;
    }

    void clearAudioState() {
        for (auto& b : bbd_) {
            b.buckets.fill(0.0f);
            b.idx = 0;
            b.clockPhase = 0.0;
            b.curOut = 0.0;
            b.reconLp.reset();
            b.downsampler.reset();
            b.skHpf.reset();
            b.coupHpf.reset();
            b.expRectEnv = kIdleFloor;
        }
        preLp_.reset();
        compRectEnv_ = kIdleFloor;
        upsampler_.reset();
        lastBbdIn_ = 0.0;
        audioDirty_ = false;
    }

    // Pure 100% wet ST-17 ensemble return (0% dry bleed, NO internal crossfade).
    // When enabled == false: flushes stale state once, sets outL = outR = 0.0, advances LFOs.
    // When enabled == true: returns 100% wet with net -1 polarity inversion relative to dryIn,
    // LEFT = -(wB * B + wAC * C), RIGHT = -(wAC * A + wB * B), normalized to unity RMS.
    inline void process(double dryIn, bool enabled, double& outL, double& outR) {
        advanceLfos();

        if (!enabled) {
            // Flush any stale BBD bucket contents once while bypassed so re-engaging
            // Ensemble mid-note never leaks old audio from a previous patch!
            if (audioDirty_) clearAudioState();
            outL = 0.0;
            outR = 0.0;
            return;
        }
        audioDirty_ = true;

        // ==================== 1. NE571 FEEDBACK 2:1 COMPRESSOR ====================
        const double compGain = std::clamp(kVref / std::max(kIdleFloor, compRectEnv_), 0.30, 2.5);
        const double compRaw = dryIn * compGain;
        const double compSig = detail::fastTanh(compRaw * 0.55) * (1.0 / 0.55);

        compRectEnv_ += (std::abs(compSig) - compRectEnv_) * rectAlpha_;
        if (compRectEnv_ < 1e-24) compRectEnv_ = 0.0;

        // ==================== 2. 3-PHASE CD4049 LFOs & Q3/Q6 VCO SWEEP ====================
        constexpr double kSin120 = 0.86602540378443864676;
        const double sS0 = slowS_;
        const double cS0 = slowC_;
        const double sSlow[3] = {
            sS0,
            -0.5 * sS0 + kSin120 * cS0,
            -0.5 * sS0 - kSin120 * cS0
        };
        const double sF0 = fastS_;
        const double cF0 = fastC_;
        const double sFast[3] = {
            sF0,
            -0.5 * sF0 + kSin120 * cF0,
            -0.5 * sF0 - kSin120 * cF0
        };

        // Closed-form Q3/Q6 astable law (+h3 flattens slow-LFO peaks into a trapezoid).
        constexpr double kH3 = 0.06;
        constexpr double kSlowNorm = 1.0 - kH3;
        constexpr double kFastMix = 4.7 / 39.0;
        constexpr double kInvMixNorm = 1.0 / (1.0 + kFastMix);
        constexpr double kTauCoeff = 3.7514 * 1.08;
        constexpr double kVamp = 1.45;
        constexpr double kVcoTrim[3] = { 0.985, 1.000, 1.015 };
        double clkIncSub[3];
        double invClkIncSub[3];
        const double invOsSr = 1.0 / osSampleRate_;
        for (int i = 0; i < 3; ++i) {
            const double s = sSlow[i];
            const double slowWave = (s + kH3 * (3.0 * s - 4.0 * s * s * s)) / kSlowNorm;
            const double mod = (slowWave + kFastMix * sFast[i]) * kInvMixNorm;
            const double vCtrl = std::max(10.8, 12.90 + kVamp * mod);
            const double tauMs = kTauCoeff * std::log((vCtrl - 5.800) / 4.3215);
            const double clkHz = std::clamp((128000.0 / tauMs) * kVcoTrim[i], 35000.0, 200000.0);
            clkIncSub[i] = clkHz * invOsSr;
            invClkIncSub[i] = 1.0 / clkIncSub[i];
        }

        // ==================== 3. OVERSAMPLED 4-POLE LPF + 3x 128-STAGE MN3009 ====================
        double subIn[4]{};
        upsampler_.upsample(compSig, osFactor_, subIn);

        double lineSub[3][4]{};
        for (int sub = 0; sub < osFactor_; ++sub) {
            const double bbdIn = preLp_.process(subIn[sub]);
            const double prevBbdIn = lastBbdIn_;
            lastBbdIn_ = bbdIn;

            for (int i = 0; i < 3; ++i) {
                auto& b = bbd_[i];
                const double boxcar = stepMn3009Line(b, prevBbdIn, bbdIn, clkIncSub[i], invClkIncSub[i]);
                const double hiss = nextBipolarNoise(b.noiseState) * hissAmp_;
                lineSub[i][sub] = b.reconLp.process(boxcar + hiss);
            }
        }
        double lineOut[3];
        for (int i = 0; i < 3; ++i) {
            lineOut[i] = bbd_[i].downsampler.downsample(lineSub[i], osFactor_);
        }

        // ==================== 4. PER-LINE HPFs, NE571 EXPANDERS & STEREO MATRIX ====================
        double expOut[3];
        for (int i = 0; i < 3; ++i) {
            auto& b = bbd_[i];
            const double hp = b.coupHpf.processFixed(b.skHpf.process(lineOut[i]));
            b.expRectEnv += (std::abs(hp) - b.expRectEnv) * rectAlpha_;
            if (b.expRectEnv < 1e-24) b.expRectEnv = 0.0;
            const double expGain = std::clamp(std::max(kIdleFloor, b.expRectEnv) / kVref, 0.30, 3.0);
            expOut[i] = hp * expGain;
        }

        constexpr double kWeightAC = 0.80283 / 1.14011; // 0.70417
        constexpr double kWeightB  = 0.80952 / 1.14011; // 0.71003
        outL = -(kWeightB * expOut[1] + kWeightAC * expOut[2]);
        outR = -(kWeightAC * expOut[0] + kWeightB * expOut[1]);
    }

private:
    static constexpr double kVref = 0.25;       // NE571 internal 0 dB reference
    static constexpr double kIdleFloor = 0.10;  // NE571 Pin 5 DC-bias idle floor (max 2.5x idle gain)

    struct BiquadTdf2 {
        double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
        double z1 = 0.0, z2 = 0.0;

        void setLowPass(double fcHz, double q, double sr) noexcept {
            const double fc = std::clamp(fcHz, 10.0, sr * 0.48);
            const double k = std::tan(detail::kPi * fc / sr);
            const double k2 = k * k;
            const double kOverQ = k / q;
            const double norm = 1.0 / (1.0 + kOverQ + k2);
            b0 = k2 * norm;
            b1 = 2.0 * b0;
            b2 = b0;
            a1 = 2.0 * (k2 - 1.0) * norm;
            a2 = (1.0 - kOverQ + k2) * norm;
        }

        void setHighPass(double fcHz, double q, double sr) noexcept {
            const double fc = std::clamp(fcHz, 1.0, sr * 0.48);
            const double k = std::tan(detail::kPi * fc / sr);
            const double k2 = k * k;
            const double kOverQ = k / q;
            const double norm = 1.0 / (1.0 + kOverQ + k2);
            b0 = norm;
            b1 = -2.0 * norm;
            b2 = norm;
            a1 = 2.0 * (k2 - 1.0) * norm;
            a2 = (1.0 - kOverQ + k2) * norm;
        }

        void reset() noexcept { z1 = z2 = 0.0; }

        inline double process(double x) noexcept {
            const double y = b0 * x + z1;
            z1 = b1 * x - a1 * y + z2;
            z2 = b2 * x - a2 * y;
            if (std::abs(z1) < 1e-24) z1 = 0.0;
            if (std::abs(z2) < 1e-24) z2 = 0.0;
            return y;
        }
    };

    // 4-pole ~19 kHz ST-17 LPF (I16, I9a/I10a/I11a): two cascaded unity-DC bilinear TDF-II biquads.
    struct FourPoleSt17Lpf {
        BiquadTdf2 sec1;
        BiquadTdf2 sec2;

        void setSampleRate(double osSr) noexcept {
            sec1.setLowPass(23778.762, 0.430260, osSr);
            sec2.setLowPass(19090.295, 1.387854, osSr);
        }

        void reset() noexcept {
            sec1.reset();
            sec2.reset();
        }

        inline double process(double x) noexcept {
            return sec2.process(sec1.process(x));
        }
    };

    struct Mn3009Line {
        std::array<float, kStages> buckets{};
        int idx = 0;
        double clockPhase = 0.0;
        double curOut = 0.0;
        double expRectEnv = kIdleFloor;
        uint32_t noiseState = 0x13579BDFu;
        FourPoleSt17Lpf reconLp;
        detail::HalfbandCascade downsampler;
        BiquadTdf2 skHpf;
        OtaHighPassFilter coupHpf;
    };

    static inline double nextBipolarNoise(uint32_t& state) noexcept {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return double(int32_t(state)) * (1.0 / 2147483648.0);
    }

    // Continuous-time boxcar average of one MN3009 staircase readout over a single sub-sample.
    static inline double stepMn3009Line(Mn3009Line& b, double prevBbdIn, double bbdIn,
                                        double inc, double invInc) noexcept {
        double nextPhase = b.clockPhase + inc;
        if (nextPhase < 1.0) {
            b.clockPhase = nextPhase;
            return b.curOut;
        }
        double tCursor = 0.0;
        double acc = 0.0;
        double curVal = b.curOut;
        while (nextPhase >= 1.0) {
            nextPhase -= 1.0;
            const double tEdge = std::clamp(1.0 - nextPhase * invInc, tCursor, 1.0);
            acc += curVal * (tEdge - tCursor);
            tCursor = tEdge;

            const double sampled = prevBbdIn + tEdge * (bbdIn - prevBbdIn);

            // Subtle MN3009 MOSFET bucket nonlinearity + physical 1-pole CTI charge residue (0.4%).
            const double sc = std::clamp(sampled, -4.8, 4.8);
            const double sClip = sc - 0.014 * sc * sc * sc;
            const double popped = double(b.buckets[b.idx]);
            curVal = 0.996 * popped + 0.004 * curVal;

            b.buckets[b.idx] = float(sClip);
            b.idx = (b.idx + 1) & (kStages - 1);
        }
        acc += curVal * (1.0 - tCursor);
        b.curOut = curVal;
        b.clockPhase = nextPhase;
        return acc;
    }

    inline void advanceLfos() noexcept {
        const double nextSlowS = slowS_ * slowCos_ + slowC_ * slowSin_;
        const double nextSlowC = slowC_ * slowCos_ - slowS_ * slowSin_;
        slowS_ = nextSlowS; slowC_ = nextSlowC;
        const double nextFastS = fastS_ * fastCos_ + fastC_ * fastSin_;
        const double nextFastC = fastC_ * fastCos_ - fastS_ * fastSin_;
        fastS_ = nextFastS; fastC_ = nextFastC;
        if ((++lfoNormCtr_ & 255u) == 0u) {
            const double rs = 1.5 - 0.5 * (slowS_ * slowS_ + slowC_ * slowC_);
            slowS_ *= rs; slowC_ *= rs;
            const double rf = 1.5 - 0.5 * (fastS_ * fastS_ + fastC_ * fastC_);
            fastS_ *= rf; fastC_ *= rf;
        }
    }

    void resetNoiseSeeds() noexcept {
        constexpr uint32_t kSeeds[3] = { 0x13579BDFu, 0x2468ACE0u, 0x9E3779B9u };
        for (int i = 0; i < 3; ++i) bbd_[i].noiseState = kSeeds[i];
    }

    void computeFilterCoeffs() {
        preLp_.setSampleRate(osSampleRate_);
        for (auto& b : bbd_) {
            b.reconLp.setSampleRate(osSampleRate_);
            b.skHpf.setHighPass(49.495, 0.6220, sampleRate_);
            b.coupHpf.setFixedCutoff(28.456, sampleRate_);
        }

        constexpr double kSlowHz = 0.6583;
        constexpr double kFastHz = 6.582;
        constexpr double kTwoPi = 2.0 * detail::kPi;
        const double slowInc = kTwoPi * kSlowHz / sampleRate_;
        const double fastInc = kTwoPi * kFastHz / sampleRate_;
        slowCos_ = std::cos(slowInc); slowSin_ = std::sin(slowInc);
        fastCos_ = std::cos(fastInc); fastSin_ = std::sin(fastInc);

        // NE571 full-wave averaging RC (R_int = 10 kOhm, C_rect = 3.3 uF -> tau = 33 ms)
        rectAlpha_ = 1.0 - std::exp(-1.0 / (0.033 * sampleRate_));
    }

    double sampleRate_ = 48000.0;
    int osFactor_ = 4;
    double osSampleRate_ = 192000.0;
    double hissAmp_ = 0.00062;
    std::array<Mn3009Line, 3> bbd_{};
    FourPoleSt17Lpf preLp_;

    double slowCos_ = 1.0, slowSin_ = 0.0, fastCos_ = 1.0, fastSin_ = 0.0;
    double rectAlpha_ = 0.000631113895;
    double compRectEnv_ = kIdleFloor;
    detail::HalfbandCascade upsampler_;
    double lastBbdIn_ = 0.0;
    double slowC_ = 1.0, slowS_ = 0.0;
    double fastC_ = 1.0, fastS_ = 0.0;
    unsigned int lfoNormCtr_ = 0;
    bool audioDirty_ = false;
};

} // namespace sx240
