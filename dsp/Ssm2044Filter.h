#pragma once

#include <algorithm>
#include <cmath>

namespace sx240 {

// Component-level Zero-Delay-Feedback (ZDF) Nonlinear SSM2044 4-pole resonant LPF.
// Models the Solid State Micro Technology SSM2044 differential-pair OTA cascade:
// - 4 cascaded 1-pole OTA integrators with soft tanh() saturation per stage
// - Negative-feedback resonance path calibrated to Kawai SX-240 Pin 2 CV:
//     Res 0..98 -> k = 0.0 .. 3.88 (just below self-oscillation)
//     Res 99    -> k = 4.35 (clean pure sine self-oscillation, stabilized by stage tanh)
// - 2x internal oversampling for crisp high-cutoff tracking and alias-free saturation.
class Ssm2044Filter {
public:
    void setSampleRate(double sr) {
        sampleRate_ = std::max(8000.0, sr);
        osSampleRate_ = sampleRate_ * 2.0;
        reset();
    }

    void reset() {
        s1_ = s2_ = s3_ = s4_ = 0.0;
        lastIn_ = 0.0;
    }

    // cutoffHz: exponential cutoff frequency in Hz (15 .. 22000)
    // k: feedback gain (0.0 .. 4.4; 4.0 = linear self-oscillation threshold)
    inline double process(double input, double cutoffHz, double k) {
        double fc = std::clamp(cutoffHz, 12.0, std::min(21000.0, osSampleRate_ * 0.44));
        double g = std::tan(3.14159265358979323846 * fc / osSampleRate_);
        double G = g / (1.0 + g);

        // 2x oversampled trapezoidal integration with linear interpolation on input
        double midIn = 0.5 * (lastIn_ + input);
        lastIn_ = input;

        processSubSample(midIn, G, k);
        return processSubSample(input, G, k);
    }

private:
    static inline double fastTanh(double x) {
        // Accurate fast Pade-style saturation matching differential-pair OTA headroom
        if (x > 3.5) return 1.0;
        if (x < -3.5) return -1.0;
        double x2 = x * x;
        return x * (27.0 + x2) / (27.0 + 9.0 * x2);
    }

    inline double processSubSample(double x, double G, double k) {
        // Pre-compute linear ZDF feedback estimate
        double G2 = G * G;
        double G3 = G2 * G;
        double G4 = G2 * G2;
        double S = G3 * s1_ + G2 * s2_ + G * s3_ + s4_;

        // Gentle SSM2044 input differential pair saturation + resonance passband compensation
        double u = (x - k * S) / (1.0 + k * G4);
        // Slight feedback boost compensates for slight low-end drop on real SSM2044 while keeping warmth
        double drive = fastTanh(u * 0.85) * (1.0 / 0.85);

        // 4 cascaded nonlinear OTA 1-pole stages
        double v1 = (drive - s1_) * G;
        double y1 = fastTanh((v1 + s1_) * 0.65) * (1.0 / 0.65);
        s1_ = y1 + v1;

        double v2 = (y1 - s2_) * G;
        double y2 = fastTanh((v2 + s2_) * 0.65) * (1.0 / 0.65);
        s2_ = y2 + v2;

        double v3 = (y2 - s3_) * G;
        double y3 = fastTanh((v3 + s3_) * 0.65) * (1.0 / 0.65);
        s3_ = y3 + v3;

        double v4 = (y3 - s4_) * G;
        double y4 = fastTanh((v4 + s4_) * 0.65) * (1.0 / 0.65);
        s4_ = y4 + v4;

        return y4;
    }

    double sampleRate_ = 48000.0;
    double osSampleRate_ = 96000.0;
    double s1_ = 0.0, s2_ = 0.0, s3_ = 0.0, s4_ = 0.0;
    double lastIn_ = 0.0;
};

} // namespace sx240
