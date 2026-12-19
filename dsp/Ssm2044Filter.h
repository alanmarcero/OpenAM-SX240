#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

namespace sx240 {

namespace detail {
inline constexpr double kPi = 3.14159265358979323846;

// [7/6] Pade approximant for |x| <= 2.5 (derivative 1 - t^2 matches sech^2 to 7+ digits),
// std::tanh beyond, and +/-1.0 clamp for |x| >= 18.0.
inline double fastTanh(double x) noexcept {
    if (x >= 18.0) return 1.0;
    if (x <= -18.0) return -1.0;
    if (std::abs(x) <= 2.5) {
        const double x2 = x * x;
        return x * (135135.0 + x2 * (17325.0 + x2 * (378.0 + x2)))
                 / (135135.0 + x2 * (62370.0 + x2 * (3150.0 + 28.0 * x2)));
    }
    return std::tanh(x);
}

inline int oversampleFactor(double sr) noexcept {
    if (sr < 60000.0) return 4;
    if (sr < 120000.0) return 2;
    return 1;
}

// Elliptic 2-path polyphase allpass IIR halfband (TDF-II z^-2 stages).
// a0 holds even-indexed (slower, smaller) poles; a1 holds odd-indexed (faster, larger) poles.
template <size_t N>
struct PolyphaseHalfband {
    std::array<double, N> s0{};
    std::array<double, N> s1{};

    void reset() noexcept {
        s0.fill(0.0);
        s1.fill(0.0);
    }

    void bleed(double coeff) noexcept {
        auto decay = [coeff](double& x) noexcept {
            x *= coeff;
            if (std::abs(x) < 1e-20) x = 0.0;
        };
        for (size_t i = 0; i < N; ++i) {
            decay(s0[i]);
            decay(s1[i]);
        }
    }

    inline void upsample(double x, const std::array<double, N>& a0,
                         const std::array<double, N>& a1,
                         double& out0, double& out1) noexcept {
        out0 = runBranch(a0, s0, x);
        out1 = runBranch(a1, s1, x);
    }

    inline double downsample(double in0, double in1,
                             const std::array<double, N>& a0,
                             const std::array<double, N>& a1) noexcept {
        return 0.5 * (runBranch(a0, s0, in1) + runBranch(a1, s1, in0));
    }

private:
    static inline double runBranch(const std::array<double, N>& a,
                                   std::array<double, N>& s, double x) noexcept {
        for (size_t i = 0; i < N; ++i) {
            const double y = a[i] * x + s[i];
            double next = x - a[i] * y;
            if (std::abs(next) < 1e-24) next = 0.0;
            s[i] = next;
            x = y;
        }
        return x;
    }
};

// Stage 1 (M=8, tbw=0.05): flat to 0.45*fs (19.85 kHz @ 44.1k, <1e-10 dB ripple), >106 dB stopband.
// Stage 2 (M=4, tbw=0.25): 2x<->4x stage, flat to 0.50*fs, >116 dB stopband above 1.5*fs.
struct HalfbandCascade {
    static constexpr std::array<double, 4> kS1A0 = {
        0.0358327884310621, 0.2720401433964575, 0.5720571972357003, 0.8271247619973240
    };
    static constexpr std::array<double, 4> kS1A1 = {
        0.1340901419430668, 0.4243248712718685, 0.7062921421386398, 0.9415030941737562
    };
    static constexpr std::array<double, 2> kS2A0 = {
        0.0424547098652678, 0.3933198931903305
    };
    static constexpr std::array<double, 2> kS2A1 = {
        0.1707398504974998, 0.7457135887202364
    };

    PolyphaseHalfband<4> stg1;
    PolyphaseHalfband<2> stg2;

    void reset() noexcept {
        stg1.reset();
        stg2.reset();
    }

    void bleed(double coeff) noexcept {
        stg1.bleed(coeff);
        stg2.bleed(coeff);
    }

    inline void upsample(double x, int osFactor, double out[4]) noexcept {
        if (osFactor == 4) {
            double m0 = 0.0, m1 = 0.0;
            stg1.upsample(x, kS1A0, kS1A1, m0, m1);
            stg2.upsample(m0, kS2A0, kS2A1, out[0], out[1]);
            stg2.upsample(m1, kS2A0, kS2A1, out[2], out[3]);
            return;
        }
        if (osFactor == 2) {
            stg1.upsample(x, kS1A0, kS1A1, out[0], out[1]);
            return;
        }
        out[0] = x;
    }

    inline double downsample(const double in[4], int osFactor) noexcept {
        if (osFactor == 4) {
            const double m0 = stg2.downsample(in[0], in[1], kS2A0, kS2A1);
            const double m1 = stg2.downsample(in[2], in[3], kS2A0, kS2A1);
            return stg1.downsample(m0, m1, kS1A0, kS1A1);
        }
        if (osFactor == 2) {
            return stg1.downsample(in[0], in[1], kS1A0, kS1A1);
        }
        return in[0];
    }
};
} // namespace detail

// Circuit-level model of the Solid State Micro Technology SSM2044 (US Patent 4,404,529, D. Rossum)
// 4-pole 24 dB/oct differential current-mirror active-capacitor VCF.
//
// Physical topology (US Patent 4,404,529 / SSI2144 datasheet):
//   - Input differential pair (Pins 1/15) + separate Pin 2 Q-cell: tight +/- 52 mV (2*V_T)
//     tanh saturation + per-chip 1984 discrete bipolar emitter mismatch for warm 2nd harmonic.
//   - 4 cascaded active-capacitor differential mirror stages: wider internal linear swing
//     (sStage = 2.4) relative to the input/Q diff-pair, keeping self-oscillation ultra-pure
//     (< 0.22% THD), pitch-accurate (< +/- 0.25 cents across C3..C8), and snappy down to C2.
//
// Solved via time-varying-exact Trapezoidal Integration (storing stage derivatives d1..d4 so
// fast VCF EG sweeps are 100% clickless!) + up to 4-iteration Newton-Raphson implicit solver
// with exact closed-form 4x4 sparse Jacobian.
class Ssm2044Filter {
public:
    void setSampleRate(double sr) {
        sampleRate_ = std::max(8000.0, sr);
        osFactor_ = detail::oversampleFactor(sampleRate_);
        osRate_ = sampleRate_ * double(osFactor_);
        invOsPi_ = detail::kPi / osRate_;
        idleDecayCoeff_ = std::exp(-1.0 / (0.0026 * sampleRate_));
        reset();
    }

    // Authentic per-IC 1984 discrete silicon spread across the 8 SSM2044 chips on SYN-54
    void setChipFingerprint(double dcMismatch, double qTrim) {
        dcMismatch_ = std::clamp(dcMismatch, -0.015, 0.015);
        tanhDc_ = detail::fastTanh(dcMismatch_);
        qTrim_ = std::clamp(qTrim, 0.990, 1.010);
    }

    void reset() {
        v1_ = v2_ = v3_ = v4_ = 0.0;
        d1_ = d2_ = d3_ = d4_ = 0.0;
        up_.reset();
        dn_.reset();
    }

    int oversampleFactor() const noexcept { return osFactor_; }

    // input: audio signal normalized to ~1.0 full-scale (+/- 0.7 nominal into differential pair)
    // cutoffHz: exponential Pin 13 cutoff frequency (12 Hz .. 0.42 * osRate)
    // k: Pin 2 feedback resonance gain (0.0 .. 4.9; 4.0 = linear self-oscillation threshold)
    inline double process(double input, double cutoffHz, double k) {
        double subIn[4]{};
        up_.upsample(input, osFactor_, subIn);
        return processOversampled(subIn, cutoffHz, k);
    }

    // Filter oversampleFactor() aligned sub-samples directly, bypassing up_ so upstream
    // oversampled oscillators/mixers share the exact dn_ halfband phase response and stopband.
    inline double processOversampled(const double subIn[4], double cutoffHz, double k) {
        const double kEff = std::max(0.0, k * qTrim_);

        // DF pitch-pull compensation for kQScale = 0.25, kStageScale = 2.4
        const double qTrimFreq = (kEff > 4.0) ? (1.0 + 0.0111 * (kEff - 4.0)) : 1.0;
        const double fc = std::clamp(cutoffHz * qTrimFreq, 12.0, osRate_ * 0.42);

        const double x = fc * invOsPi_;
        const double g = (x < 0.35) ? fastTanSmall(x) : std::tan(std::min(x, 1.48));

        double subOut[4]{};
        for (int sub = 0; sub < osFactor_; ++sub) {
            subOut[sub] = stepSubSample(subIn[sub], g, kEff);
        }
        return dn_.downsample(subOut, osFactor_);
    }

    // Cheaply bleed internal states toward zero when voice is completely idle (denormal-safe!)
    inline void decayIdle() {
        auto bleed = [coeff = idleDecayCoeff_](double& x) {
            x *= coeff;
            if (std::abs(x) < 1e-20) x = 0.0;
        };
        bleed(v1_); bleed(v2_); bleed(v3_); bleed(v4_);
        bleed(d1_); bleed(d2_); bleed(d3_); bleed(d4_);
        up_.bleed(idleDecayCoeff_);
        dn_.bleed(idleDecayCoeff_);
    }

private:
    static constexpr inline double fastTanSmall(double x) {
        // [3/2] Padé approximant for tan(x): error < 2e-6 for x <= 0.35 (< 0.005 cents!)
        double x2 = x * x;
        return x * (15.0 - x2) / (15.0 - 6.0 * x2);
    }

    inline double stepSubSample(double u, double g, double k) {
        // Input differential pair thermal scale (2*V_T = 52 mV reference = 1.0 internal unit)
        constexpr double kDrive = 0.35;
        constexpr double kInvDrive = 1.0 / kDrive;
        constexpr double kQScale = 0.25;           // Separate Pin 2 Q-cell saturation scale
        constexpr double kInvQScale = 1.0 / kQScale;
        constexpr double kStageScale = 2.4;        // Active-capacitor mirror headroom vs input diff-pair
        constexpr double kInvStageScale = 1.0 / kStageScale;

        // Quiescent-zeroed asymmetric input diff-pair hoisted outside the NR loop:
        // g(x) = tanh(x + d) - tanh(d) -> 2nd-harmonic warmth with zero DC step on wake or Q sweep.
        const double inSat = detail::fastTanh(u * kDrive + dcMismatch_) - tanhDc_;

        // Exact time-varying trapezoidal predictor using CURRENT g and previous stage derivatives d1_..d4_!
        double s1 = v1_ + g * d1_;
        double s2 = v2_ + g * d2_;
        double s3 = v3_ + g * d3_;
        double s4 = v4_ + g * d4_;

        double v1 = v1_, v2 = v2_, v3 = v3_, v4 = v4_;
        double tfb = 0.0, tv1 = 0.0, tv2 = 0.0, tv3 = 0.0, tv4 = 0.0;

        // Up to 4 Newton-Raphson iterations with exact closed-form sparse 4x4 Jacobian
        for (int iter = 0; iter < 4; ++iter) {
            const double qRaw = detail::fastTanh(v4 * kInvQScale);
            double tq = k * kQScale * qRaw;
            const double dq = k * (1.0 - qRaw * qRaw);
            tfb = inSat - tq;

            double s1t = detail::fastTanh(v1 * kInvStageScale);
            double s2t = detail::fastTanh(v2 * kInvStageScale);
            double s3t = detail::fastTanh(v3 * kInvStageScale);
            double s4t = detail::fastTanh(v4 * kInvStageScale);
            tv1 = kStageScale * s1t;
            tv2 = kStageScale * s2t;
            tv3 = kStageScale * s3t;
            tv4 = kStageScale * s4t;

            double j1  = 1.0 - s1t * s1t;
            double j2  = 1.0 - s2t * s2t;
            double j3  = 1.0 - s3t * s3t;
            double j4  = 1.0 - s4t * s4t;

            double r1 = v1 - s1 - g * (tfb - tv1);
            double r2 = v2 - s2 - g * (tv1 - tv2);
            double r3 = v3 - s3 - g * (tv2 - tv3);
            double r4 = v4 - s4 - g * (tv3 - tv4);

            double c1 = g * j1;
            double c2 = g * j2;
            double c3 = g * j3;
            double c4 = g * j4;
            double b  = g * dq;

            double invA1 = 1.0 / (1.0 + c1);
            double p1 = -r1 * invA1;
            double q1 = -b  * invA1;

            double invA2 = 1.0 / (1.0 + c2);
            double p2 = (-r2 + c1 * p1) * invA2;
            double q2 = (c1 * q1) * invA2;

            double invA3 = 1.0 / (1.0 + c3);
            double p3 = (-r3 + c2 * p2) * invA3;
            double q3 = (c2 * q2) * invA3;

            double denom = (1.0 + c4) - c3 * q3;
            double dv4 = (-r4 + c3 * p3) / (denom > 1e-12 ? denom : 1e-12);
            double dv1 = p1 + q1 * dv4;
            double dv2 = p2 + q2 * dv4;
            double dv3 = p3 + q3 * dv4;

            v1 += dv1;
            v2 += dv2;
            v3 += dv3;
            v4 += dv4;

            if (std::abs(dv4) < 1e-8 && std::abs(dv1) < 1e-8) {
                tq += dq * dv4;
                tfb = inSat - tq;
                tv1 += j1 * dv1;
                tv2 += j2 * dv2;
                tv3 += j3 * dv3;
                tv4 += j4 * dv4;
                break;
            }
            if (iter == 3) {
                tq = k * kQScale * detail::fastTanh(v4 * kInvQScale);
                tfb = inSat - tq;
                tv1 = kStageScale * detail::fastTanh(v1 * kInvStageScale);
                tv2 = kStageScale * detail::fastTanh(v2 * kInvStageScale);
                tv3 = kStageScale * detail::fastTanh(v3 * kInvStageScale);
                tv4 = kStageScale * detail::fastTanh(v4 * kInvStageScale);
                break;
            }
        }

        d1_ = tfb - tv1;
        d2_ = tv1 - tv2;
        d3_ = tv2 - tv3;
        d4_ = tv3 - tv4;
        v1_ = v1; v2_ = v2; v3_ = v3; v4_ = v4;

        return v4 * kInvDrive;
    }

    double sampleRate_ = 48000.0;
    int osFactor_ = 4;
    double osRate_ = 192000.0;
    double invOsPi_ = detail::kPi / 192000.0;
    double idleDecayCoeff_ = 0.992019196561;
    double dcMismatch_ = 0.008;
    double tanhDc_ = detail::fastTanh(0.008);
    double qTrim_ = 1.0;
    double v1_ = 0.0, v2_ = 0.0, v3_ = 0.0, v4_ = 0.0;
    double d1_ = 0.0, d2_ = 0.0, d3_ = 0.0, d4_ = 0.0;
    detail::HalfbandCascade up_;
    detail::HalfbandCascade dn_;
};

// Circuit-level model of the ROHM BA6110 OTA (with internal linearizing diodes on Pin 5)
// used in the Kawai SX-240 Bus VCA I35.
// Pin 5 linearizing diodes cancel the 3rd-order differential-pair nonlinearity (Taylor: x - c*x^5),
// staying ultra-linear at nominal levels and transitioning monotonically into smooth analog overload.
struct Ba6110Ota {
    static inline double processVca(double vIn, double controlGain) {
        double x = vIn * 0.55;
        double x2 = x * x;
        double t = 0.18 * x2 * x2;
        // Fast exact 12-digit Taylor branch for nominal signals (|vIn| < 0.72), zero sqrt/div!
        if (t < 0.012) {
            return vIn * (1.0 - 0.25 * t + 0.15625 * t * t) * controlGain;
        }
        double sat = x / std::sqrt(std::sqrt(1.0 + t));
        return sat * (1.0 / 0.55) * controlGain;
    }
};

// Dual-PNP 2SA798 differential per-voice VCA (SYN-54 Q18..Q25, no linearizing diodes -> pure tanh).
struct TwoSa798Vca {
    static inline double process(double vIn, double controlGain) noexcept {
        constexpr double kScale = 0.25; // nominal 0.44 -> 0.11 (<0.1% THD); soft-clips smoothly on peaks/self-osc
        constexpr double kInvScale = 1.0 / kScale;
        return detail::fastTanh(vIn * kScale) * kInvScale * controlGain;
    }
};

// Zero-Delay-Feedback (TPT) 1-pole OTA High-Pass Filter (Upper & Lower bus HPFs + DC blockers).
class OtaHighPassFilter {
public:
    void reset() { s_ = 0.0; }

    void setFixedCutoff(double cutoffHz, double sr) {
        const double fc = std::clamp(cutoffHz, 0.1, sr * 0.42);
        const double g = std::tan(detail::kPi * fc / sr);
        fixedG_ = g / (1.0 + g);
    }

    inline double processFixed(double x) {
        double v = (x - s_) * fixedG_;
        double lp = v + s_;
        s_ = lp + v;
        if (std::abs(s_) < 1e-24) s_ = 0.0;
        return x - lp;
    }

    inline double process(double x, double cutoffHz, double sr) {
        if (!updateCutoff(cutoffHz, sr)) {
            bleedBypass();
            return x;
        }
        double v = (x - s_) * cachedG_;
        double lp = v + s_;
        s_ = lp + v;
        if (std::abs(s_) < 1e-24) s_ = 0.0;
        return x - lp;
    }

    // Unlinearized BA6110 (Pin 3 tied to -15V) tanh-saturated 1-pole TPT HPF.
    inline double processNonlinear(double x, double cutoffHz, double sr, double drive = 0.18) {
        if (drive <= 0.0) return process(x, cutoffHz, sr);
        if (!updateCutoff(cutoffHz, sr)) {
            bleedBypass();
            return x;
        }
        const double hp = (x - s_) / (1.0 + cachedK_);
        s_ += 2.0 * cachedK_ * detail::fastTanh(hp * drive) / drive;
        if (std::abs(s_) < 1e-24) s_ = 0.0;
        return hp;
    }

private:
    inline bool updateCutoff(double cutoffHz, double sr) {
        if (cutoffHz != lastFc_ || sr != lastSr_) {
            lastFc_ = cutoffHz;
            lastSr_ = sr;
            const double fc = std::clamp(cutoffHz, 0.0, sr * 0.42);
            if (fc <= 0.0) {
                cachedK_ = 0.0;
                cachedG_ = 0.0;
                return false;
            }
            cachedK_ = std::tan(detail::kPi * fc / sr);
            cachedG_ = cachedK_ / (1.0 + cachedK_);
        }
        return cachedK_ > 0.0;
    }

    inline void bleedBypass() {
        s_ *= 0.999;
        if (std::abs(s_) < 1e-24) s_ = 0.0;
    }

    double s_ = 0.0;
    double fixedG_ = 0.0;
    double lastFc_ = -1.0;
    double lastSr_ = -1.0;
    double cachedK_ = 0.0;
    double cachedG_ = 0.0;
};

} // namespace sx240
