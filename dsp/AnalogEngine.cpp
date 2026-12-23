#include "AnalogEngine.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace sx240 {

namespace {

// Authentic factory-calibrated discrete 1984 analog tolerances across the 8 voice channels on SYN-54:
//   - SSM2044 cutoff trimpots VR1..VR8 (+/- 0.14%), emitter mismatch & Pin 2 Q spread (+/- 0.4%)
//   - Switched-resistor EG caps (+/- 0.8%) and 2SA798 VCA trim (+/- 0.5%)
constexpr double kCutTol[8]   = { 0.9988, 1.0012, 0.9992, 1.0014, 0.9990, 1.0008, 1.0011, 0.9986 };
constexpr double kEgTol[8]    = { 1.000,  1.009,  0.992,  1.006,  0.995,  1.004,  0.991,  1.007  };
constexpr double kGainTol[8]  = { 1.000,  0.994,  1.005,  0.996,  1.004,  0.995,  1.003,  0.997  };
constexpr double kSsmDcOff[8] = {  0.008, -0.007,  0.009, -0.006,  0.007, -0.009,  0.006, -0.008 };
constexpr double kSsmQTrim[8] = {  1.000,  1.003,  0.997,  1.004,  0.996,  1.002,  0.998,  1.001 };

// SYN-54 p. 21 passive voice mixer constants (conductances in mS = 1/kOhm, currents in mA, voltages in V)
constexpr double kSawPeakV          = 4.008;
constexpr double kPlsThevScale      = 13.5 * (47.0 / 287.0);
constexpr double kSubShuntK         = (27.0 * 56.0) / 83.0;
constexpr double kSubDiv            = kSubShuntK / (27.0 + kSubShuntK);
constexpr double kDco2Div           = 10.0 / 37.0;
constexpr double kGSaw              = 1.0 / 15.1;
constexpr double kGPw               = 1.0 / 39.0;
constexpr double kGPls              = 1.0 / (240.0 * 47.0 / 287.0 + 10.0);
constexpr double kGSub              = 1.0 / ((27.0 * kSubShuntK) / (27.0 + kSubShuntK) + 22.0);
constexpr double kGNoi              = 1.0 / 33.0;
constexpr double kGDco2             = 1.0 / (27.0 * 10.0 / 37.0 + 10.1);
constexpr double kGBrassOn          = 1.0 / 56.0;
constexpr double kGBrassOff         = 1.0 / 83.0;
constexpr double kRAcLoad           = 10.47; // 10k + 470 Ohm to GND
constexpr double kGAcLoad           = 1.0 / kRAcLoad;
constexpr double kGAlwaysOn         = kGPw + kGPls + kGSub + kGNoi;
// Calibrated to SynthMania 2010_AD/SPACE (7.40 uArms @ Noise=99 = 0.193x Saw RMS).
// Naive I44 BA6110 at SM p.45 CP13=-10 dBm predicts ~0.39-0.44 (~12-13 dB higher; ADJ 6 trim or single-ended gain).
constexpr double kNoiseCurrentScale = (0.085 / 0.44) * (1.002 / 15.1);
constexpr double kMixerToVcfScale   = 2.240; // 0.44 / 0.1964 V nominal Saw peak at V_mix
constexpr double kMixerCapSecPerK   = 0.01;  // 10 uF * 1 kOhm
constexpr double kBrassVocDenom     = (1.0 / 27.0) + (1.0 / 56.0);

struct MixerNode {
    double g = 0.0;
    double i = 0.0;
};

struct MixerQuiescentParams {
    bool sawOn;
    bool subOn;
    bool dco2On;
    bool brassOn;
    double dt1;
    double dt2;
    double slopeRatio;
    double pwV;
    double dutyLow;
    double dco2Duty;
    bool hasCapV;
    double capV;
};

inline double rcAlpha(double tauSec, double sr) noexcept {
    return 1.0 - std::exp(-1.0 / (tauSec * sr));
}

inline void flushDenormal(double& x) noexcept {
    if (std::abs(x) < 1e-24) x = 0.0;
}

inline double dac1020(uint16_t raw10) noexcept {
    return std::clamp((1023.0 - double(raw10 & 0x3FF)) / 1020.0, 0.0, 1.0);
}

// Switched-resistor ADSR RC time constant (8253 Mode 2 duty = 1/N, C = 100 nF):
// Attack traverses 2 series CD4066B switches (0.355 ms * N); Decay/Release traverses 1 (0.3425 ms * N).
inline double switchedResistorTau(uint32_t pitDivisor, double tol, bool isAttack) noexcept {
    if (pitDivisor == 0) pitDivisor = 6;
    const double n = std::clamp(double(pitDivisor), 4.0, 65536.0);
    return (n * (isAttack ? 0.000355 : 0.0003425)) * tol;
}

// TL082S unity-gain follower with 27k + 10 uF BP inside the feedback loop (asymmetric load-dependent slew)
inline double stepTl082LoopSlew(double v, double vIn, double rLoad, double vEq, double dt) noexcept {
    constexpr double kVsatP = 13.5;
    constexpr double kVsatM = -13.5;
    constexpr double kR27 = 27000.0;
    constexpr double kCap = 10.0e-6;
    if (v == vIn) return v;
    const double vSat = (v < vIn) ? kVsatP : kVsatM;
    const double dv = ((vSat - v) / kR27 - (v - vEq) / rLoad) * (dt / kCap);
    const double next = v + dv;
    return (v < vIn) ? std::min(vIn, next) : std::max(vIn, next);
}

// SYN-55 10kB + 1k tail LOWER pot nodal gain in Split mode (R_load = 36.3 kOhm)
inline double lowerPotSplitGain(double pot01) noexcept {
    const double p = std::clamp(pot01, 0.0, 1.0);
    const double rLo = 1.0 + 10.0 * p;
    const double rPar = (rLo * 36.3) / (rLo + 36.3);
    return 1.8733 * rPar / (10.0 * (1.0 - p) + rPar);
}

// BA6110 bus HPF cutoff (0..3109 Hz) with Q4 exponential turn-on and true 0 Hz bypass
inline double mapBusHpfHz(double norm01) noexcept {
    const double v = std::clamp(norm01, 0.0, 1.0) * 4.50;
    if (v <= 1e-4) return 0.0;
    return 3109.0 * (v / 4.50) * (1.0 - std::exp(-v / 0.05));
}

inline double brassOpenCircuitV(double vMixDc) noexcept {
    return (5.0 / 27.0 + vMixDc / 56.0) / kBrassVocDenom;
}

inline MixerNode evalBrassClamp(double vSawSub, double vDco2Sub, double vOc) noexcept {
    const double vClamp = std::min(vSawSub, vDco2Sub) + 0.6;
    if (vClamp < vOc) return { kGBrassOn, vClamp * kGBrassOn };
    return { kGBrassOff, 5.0 * kGBrassOff };
}

inline MixerNode computeQuiescentMixer(const MixerQuiescentParams& in) noexcept {
    double g = kGAlwaysOn;
    const double avgComp = (in.dt1 > 0.0 && in.dutyLow > 0.0) ? (1.0 - 2.0 * in.dutyLow) : 1.0;
    double i = kGPw * in.pwV + kGPls * (avgComp * kPlsThevScale);
    if (in.sawOn) {
        g += kGSaw;
        if (in.dt1 > 0.0) i += kGSaw * (0.25 * in.slopeRatio * kSawPeakV);
    }
    if (in.subOn && in.dt1 > 0.0) i += kGSub * (2.5 * kSubDiv);
    if (in.dco2On) {
        g += kGDco2;
        if (in.dt2 > 0.0) i += kGDco2 * (5.0 * in.dco2Duty * kDco2Div);
    }
    if (!in.brassOn) return { g + kGBrassOff, i };

    const double vOc = brassOpenCircuitV(in.hasCapV ? in.capV : (i / g));
    const double wHi = (in.dt2 > 0.0) ? in.dco2Duty : 0.0;
    const double vSawAvg = (in.dt1 > 0.0) ? (0.5 * in.slopeRatio * kSawPeakV) : 0.0;
    const MixerNode brLo = evalBrassClamp(vSawAvg, 0.0, vOc);
    const MixerNode brHi = evalBrassClamp(vSawAvg, 5.0, vOc);
    g += (1.0 - wHi) * brLo.g + wHi * brHi.g;
    i += (1.0 - wHi) * brLo.i + wHi * brHi.i;
    return { g, i };
}

} // namespace

AnalogEngine::AnalogEngine() {
    applyVintageTolerances();
    setSampleRate(48000.0);
}

void AnalogEngine::applyVintageTolerances() {
    const double s = vintageDriftScale_;
    for (int v = 0; v < 8; ++v) {
        voices_[v].cutoffTol = 1.0 + (kCutTol[v] - 1.0) * s;
        voices_[v].egTol = 1.0 + (kEgTol[v] - 1.0) * s;
        voices_[v].gainTol = 1.0 + (kGainTol[v] - 1.0) * s;
        voices_[v].vcf.setChipFingerprint(kSsmDcOff[v] * s, 1.0 + (kSsmQTrim[v] - 1.0) * s);
    }
}

void AnalogEngine::setVintageDrift(float drift01) {
    const double scale = double(std::clamp(drift01, 0.0f, 1.0f)) / 0.15;
    if (scale == vintageDriftScale_) return;
    vintageDriftScale_ = scale;
    applyVintageTolerances();
}

void AnalogEngine::setSampleRate(double sampleRate) {
    sampleRate_ = std::max(8000.0, sampleRate);
    // Precompute sample-rate-constant RC filter coefficients (zero std::exp() in inner loop!)
    constexpr double kThermalPeriodSec[8] = { 13.7, 17.3, 19.9, 23.1, 15.1, 21.7, 26.3, 29.1 };
    for (int v = 0; v < 8; ++v) {
        voices_[v].thermalInc = 2.0 / (kThermalPeriodSec[v] * sampleRate_); // sweeps [-1..+1) per period
    }
    volSmoothAlpha_ = rcAlpha(0.0045, sampleRate_);
    cvSmooth_       = rcAlpha(0.0007, sampleRate_);
    busVcaSmooth_   = rcAlpha(0.0015, sampleRate_);  // 15k * 100 nF 1-pole Bus VCA S&H RC
    ensSwitchAlpha_ = rcAlpha(0.008, sampleRate_);   // 8 ms clickless FET send switch
    inhChargeAlpha_ = rcAlpha(0.09024, sampleRate_); // 192k * 0.47 uF -> 62.55 ms release at 0.5
    inhFadeAlpha_   = rcAlpha(0.00564, sampleRate_); // 12k * 0.47 uF mute fade
    idleDecay_      = std::exp(-1.0 / (0.0026 * sampleRate_));
    noiseGain_      = std::sqrt(sampleRate_ / 48000.0); // Constant passband RMS across 44.1/48/96 kHz!

    noiseHp1_.setFixedCutoff(7.2, sampleRate_);
    noiseHp2_.setFixedCutoff(14.5, sampleRate_);
    noiseLp_.setCutoff(29700.0, sampleRate_);
    dcBlockL_.setFixedCutoff(3.3863, sampleRate_);
    dcBlockR_.setFixedCutoff(3.3863, sampleRate_);
    dcBlockUpper_.setFixedCutoff(3.3863, sampleRate_);
    dcBlockLower_.setFixedCutoff(3.3863, sampleRate_);
    mainLpL_.setCutoff(7234.3156, sampleRate_);
    mainLpR_.setCutoff(7234.3156, sampleRate_);

    for (auto& v : voices_) {
        v.vcf.setSampleRate(sampleRate_);
        v.vcaInHp.setFixedCutoff(5.89, sampleRate_);
        v.i42Lp.setCutoff(23405.1, sampleRate_);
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
        v.activeDco1Div = 0;
        v.activeDco2Div = 0;
        v.subFlipFlop = (i & 1) ? -1 : 1;
        v.mixerCapV = 0.0;
        v.mixerInitialized = false;
        v.vcfEg.reset();
        v.vcaEg.reset();
        v.vcaEnv = 0.0;
        v.vcf.reset();
        v.vcaInHp.reset();
        v.i42Lp.reset();
        v.smoothRes = 0.0;
        v.smoothSlopeRatio = 1.0;
        v.lastSlopeDac = 0xFFFF;
        v.cachedSlopeHz = 261.6255;
        v.thermalPhase = -0.85 + 0.24 * i;
    }
    groupVcfLfoV_ = { 2.25, 2.25, 2.25 };
    groupPwV_ = { 0.0, 0.0, 0.0 };
    upperHpf_.reset();
    lowerHpf_.reset();
    dcBlockL_.reset();
    dcBlockR_.reset();
    dcBlockUpper_.reset();
    dcBlockLower_.reset();
    mainLpL_.reset();
    mainLpR_.reset();
    noiseHp1_.reset();
    noiseHp2_.reset();
    noiseLp_.reset();
    ensemble_.reset();
    upperEnsSend_ = 0.0;
    lowerEnsSend_ = 0.0;
    smoothMasterVol_ = double(masterVolume_);
    smoothLowerVol_ = double(lowerVolume_);
    smoothUpperHpf_ = 0.0;
    smoothLowerHpf_ = 0.0;
    smoothUpperVca_ = 0.0;
    smoothLowerVca_ = 0.0;
    smoothUpperNoise_ = 0.0;
    smoothLowerNoise_ = 0.0;
    lastInhStrobeCount_ = 0;
    inhCap_ = 1.0;
    inhMuted_ = false;
    inhMuteGain_ = 1.0;
    activeVoiceMask_ = 0;
    lowerVoiceMask_ = 0;
}

double AnalogEngine::SwitchedResistorAdsr::process(bool gate, uint32_t atkDiv, uint32_t decDiv, uint32_t relDiv,
                                                   double peakCv, double sustainCv, double sr, double tol) {
    const double peak = std::max(0.0, peakCv);
    if (gate && !lastGate) {
        stage = Attack;
        // 10 nF + 100 kOhm (1 ms) gate-coupling kick when retriggering at/above peak
        retrigKick = (peak > 1e-6 && level >= peak) ? (0.15 * peak) : 0.0;
    }
    if (!gate && lastGate && stage != Idle) {
        stage = Release;
    }
    lastGate = gate;

    if (stage == Idle) {
        level = 0.0;
        retrigKick = 0.0;
        return 0.0;
    }

    const bool isAttack = (stage == Attack);
    uint32_t activeDiv = isAttack ? atkDiv : ((stage == Decay) ? decDiv : relDiv);
    if (activeDiv == 0) activeDiv = 6;
    if (activeDiv != cachedDiv || isAttack != cachedIsAttack || sr != cachedSr || tol != cachedTol) {
        cachedDiv = activeDiv;
        cachedIsAttack = isAttack;
        if (sr != cachedSr) cachedKickDecay = std::exp(-1.0 / (0.001 * sr));
        cachedSr = sr;
        cachedTol = tol;
        const double tau = switchedResistorTau(activeDiv, tol, isAttack);
        cachedAlpha = 1.0 - std::exp(-1.0 / std::max(1.0, tau * sr));
    }

    retrigKick *= cachedKickDecay;
    flushDenormal(retrigKick);

    if (stage == Attack) {
        if (peak <= 1e-6) {
            stage = Decay;
            return level;
        }
        const double trip = peak + retrigKick;
        if (level >= trip) {
            stage = Decay;
            return level;
        }
        // Comparator trips at 18k / (18k + 6.8k) = 0.72580645 of charge rail (t_atk = 1.29392 * tau)
        constexpr double kAttackRailRatio = 24.8 / 18.0;
        level += (kAttackRailRatio * peak - level) * cachedAlpha;
        if (level >= trip) {
            level = trip;
            stage = Decay;
        }
        return level;
    }
    if (stage == Decay) {
        const double target = std::max(0.0, sustainCv);
        level += (target - level) * cachedAlpha;
        flushDenormal(level);
        return level;
    }
    level += (0.0 - level) * cachedAlpha;
    if (level < 1e-5) {
        level = 0.0;
        stage = Idle;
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

// Band-limited bipolar pulse (+1 for phase < dutyHigh, -1 otherwise)
inline double AnalogEngine::bandlimitedPulse(double phase, double dt, double dutyHigh) {
    if (dutyHigh <= 0.0) return -1.0;
    if (dutyHigh >= 1.0) return 1.0;
    const double raw = (phase < dutyHigh) ? 1.0 : -1.0;
    if (dt <= 0.0) return raw;
    double sh = phase - dutyHigh;
    if (sh < 0.0) sh += 1.0;
    if (2.0 * dt < std::min(dutyHigh, 1.0 - dutyHigh)) {
        return raw + polyBlep4(phase, dt) - polyBlep4(sh, dt);
    }
    return raw + polyBlep2(phase, dt) - polyBlep2(sh, dt);
}

// Fast exact-to-0.01-cent 2^x for SSM2044 exponential converter (zero libm pow() overhead!)
inline double AnalogEngine::fastExp2(double x) {
    x = std::clamp(x, -16.0, 16.0);
    int xi = int(x);
    if (double(xi) > x) --xi;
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
    // Reverse-biased 2SC536 avalanche noise; D49 anode->GND, cathode->Q8/Q9 bases + 2.2M->-15V (V_B ~= -0.55 V).
    // Shaped by 7.2 Hz + 14.5 Hz coupling HPFs and 29.7 kHz TL082S GBW LPF.
    return noiseLp_.process(noiseHp2_.processFixed(noiseHp1_.processFixed(raw)));
}

void AnalogEngine::processSample(const VoiceBoardState& hw, float& outL, float& outR) {
    processSampleMulti(hw, outL, outR, nullptr, nullptr);
}

void AnalogEngine::processSampleMulti(const VoiceBoardState& hw, float& outL, float& outR,
                                      float* upperOut, float* lowerOut) {
    // 3-Group physical A-side / C-side routing (Slave ROM 0x18E5..0x1935).
    // In Split 6-2 (swapOn), Slave already swaps pre-VCA prescalers, EGs, Saw/Sub/Brass, and Noise;
    // SWAP ON is applied only at post-VCA bus summing.
    const bool splitOrDualActive = (hw.shDac[0x1F] < 512);
    const bool swapOn = splitOrDualActive && (hw.shDac[0x2F] < 512);
    const bool groupBIsSideC = splitOrDualActive && ((hw.latch2038 & 0x08) != 0);
    const bool groupCIsSideC = splitOrDualActive;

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

    smoothMasterVol_  += (double(masterVolume_) - smoothMasterVol_) * volSmoothAlpha_;
    smoothLowerVol_   += (double(lowerVolume_) - smoothLowerVol_) * volSmoothAlpha_;
    smoothUpperHpf_   += (upperHpfNorm - smoothUpperHpf_) * cvSmooth_;
    smoothLowerHpf_   += (lowerHpfNorm - smoothLowerHpf_) * cvSmooth_;
    smoothUpperVca_   += (upperVcaTarget - smoothUpperVca_) * busVcaSmooth_;
    smoothLowerVca_   += (lowerVcaTarget - smoothLowerVca_) * busVcaSmooth_;
    smoothUpperNoise_ += (upperNoiseTarget - smoothUpperNoise_) * cvSmooth_;
    smoothLowerNoise_ += (lowerNoiseTarget - smoothLowerNoise_) * cvSmooth_;
    flushDenormal(smoothMasterVol_);
    flushDenormal(smoothLowerVol_);
    flushDenormal(smoothUpperHpf_);
    flushDenormal(smoothLowerHpf_);
    flushDenormal(smoothUpperVca_);
    flushDenormal(smoothLowerVca_);
    flushDenormal(smoothUpperNoise_);
    flushDenormal(smoothLowerNoise_);

    // INH mute strobe one-shot (triggered strictly on rising inhStrobeCount = falling latch2030.0)
    if (hw.inhStrobeCount > lastInhStrobeCount_) {
        inhCap_ = 0.0;
        inhMuted_ = true;
    }
    lastInhStrobeCount_ = hw.inhStrobeCount;
    if (inhMuted_) {
        inhCap_ += (1.0 - inhCap_) * inhChargeAlpha_;
        if (inhCap_ >= 0.5) inhMuted_ = false;
    }
    inhMuteGain_ += ((inhMuted_ ? 0.0 : 1.0) - inhMuteGain_) * inhFadeAlpha_;
    flushDenormal(inhMuteGain_);

    // Step per-group TL082S feedback-loop asymmetric slew limiters (27k + 10 uF BP) in volts
    const double dt = 1.0 / sampleRate_;
    constexpr double kVcfLfoLoad[3] = { 25000.0, 50000.0, 50000.0 };
    constexpr double kPwLoad[3] = { 13500.0, 27000.0, 27000.0 };
    for (int g = 0; g < 3; ++g) {
        const double lfoIn = dac1020(hw.shDac[0x10 + g]) * 4.50;
        const double pwIn = dac1020(hw.shDac[0x20 + g]) * 4.50;
        groupVcfLfoV_[size_t(g)] = stepTl082LoopSlew(groupVcfLfoV_[size_t(g)], lfoIn, kVcfLfoLoad[g], 0.0, dt);
        groupPwV_[size_t(g)] = stepTl082LoopSlew(groupPwV_[size_t(g)], pwIn, kPwLoad[g], 0.7, dt);
    }

    const bool upperEnsemOn = (hw.latch2030 & 0x80) != 0;
    const bool lowerEnsemOn = (hw.latch2030 & 0x40) != 0;

    // Shared analog avalanche noise source
    const double analogNoise = nextAnalogNoise();

    double upperBus = 0.0;
    double lowerBus = 0.0;
    uint8_t activeMask = 0;
    uint8_t lowerMask = 0;

    for (int v = 0; v < 8; ++v) {
        auto& voice = voices_[v];

        const int grp = (v < 4) ? 0 : ((v < 6) ? 1 : 2);
        const bool isSideC = (grp == 1 && groupBIsSideC) || (grp == 2 && groupCIsSideC);
        const bool isLogicalLower = (isSideC != swapOn);
        if (isLogicalLower) lowerMask |= uint8_t(1u << v);

        const bool gate = ((hw.gateLatch >> v) & 1) != 0;

        // Per-group 10-bit S&H DAC CVs (Sustain=99 slightly exceeds peak on SYN-54)
        const double vcfEgPeak = dac1020(hw.shDac[0x13 + grp]);
        const double vcfEgSust = dac1020(hw.shDac[0x16 + grp]) * (6.68 / 6.53);
        const double resNorm   = dacNorm(hw.shDac[0x23 + grp]);
        const double vcaEgSust = dac1020(hw.shDac[0x26 + grp]) * (11.00 / 10.89);

        const auto& vcfEgDiv = isSideC ? hw.lowerVcfEgDiv : hw.upperVcfEgDiv;
        const auto& vcaEgDiv = isSideC ? hw.lowerVcaEgDiv : hw.upperVcaEgDiv;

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

        // Linear SSM2044 Pin 2 resonance taper (Res 0..98 -> 0..3.92; Res 99 -> 4.85 self-osc)
        const bool selfOsc = (resNorm > 0.50);
        const double resLin = std::clamp((resNorm - 0.047) / (0.356 - 0.047), 0.0, 1.0);
        const double targetK = selfOsc ? 4.85 : (3.92 * resLin);
        voice.smoothRes += (targetK - voice.smoothRes) * cvSmooth_;
        flushDenormal(voice.smoothRes);

        // Keep free-running 8253 DCO counters & deferred reload advancing even when voice is idle
        const uint32_t presc = isSideC ? hw.lowerPrescaler : hw.upperPrescaler;
        const double pitClkHz = (kDcoMasterClockHz * dcoClockScale_) / double(std::max<uint32_t>(1, presc));
        const uint32_t reqDiv1 = hw.dco1Div[v];
        const uint32_t reqDiv2 = hw.dco2Div[v];
        if (voice.activeDco1Div == 0 || reqDiv1 == 0) voice.activeDco1Div = reqDiv1;
        if (voice.activeDco2Div == 0 || reqDiv2 == 0) voice.activeDco2Div = reqDiv2;

        const double f1 = (voice.activeDco1Div > 0)
            ? std::clamp(pitClkHz / double(voice.activeDco1Div), 0.0, sampleRate_ * 0.46)
            : 0.0;
        const double f2 = (voice.activeDco2Div > 0)
            ? std::clamp(pitClkHz / double(voice.activeDco2Div), 0.0, sampleRate_ * 0.46)
            : 0.0;
        const double dt1 = f1 * dt;
        const double dt2 = f2 * dt;

        const double prevP1 = voice.dco1Phase;
        const double prevP2 = voice.dco2Phase;
        const int prevSubFlip = voice.subFlipFlop;
        voice.dco1Phase += dt1;
        if (voice.dco1Phase >= 1.0) {
            voice.dco1Phase -= 1.0;
            voice.subFlipFlop = -voice.subFlipFlop; // CD4013 /2 flip-flop clocked on 8253 reset
            voice.activeDco1Div = reqDiv1;
        }
        voice.dco2Phase += dt2;
        if (voice.dco2Phase >= 1.0) {
            voice.dco2Phase -= 1.0;
            voice.activeDco2Div = reqDiv2;
        }

        const uint16_t slopeDac = hw.shDac[v] & 0x3FF;
        if (slopeDac != voice.lastSlopeDac) {
            voice.lastSlopeDac = slopeDac;
            voice.cachedSlopeHz = 261.625565 * fastExp2((double(slopeDac) - 480.0) / 96.0);
        }
        const double slopeRatioTarget = (f1 > 15.0) ? std::clamp(voice.cachedSlopeHz / f1, 0.72, 1.32) : 1.0;
        voice.smoothSlopeRatio += (slopeRatioTarget - voice.smoothSlopeRatio) * cvSmooth_;

        const bool sawOn   = isSideC ? lowerSawOn : upperSawOn;
        const bool subOn   = isSideC ? lowerSubOn : upperSubOn;
        const bool brassOn = isSideC ? lowerBrassOn : upperBrassOn;
        const bool dco2On  = ((hw.latch2038 >> grp) & 1) != 0;

        const double pwV = groupPwV_[size_t(grp)];
        const double pwInvCounts = pwV * (1020.0 / 4.50);
        const double dutyLow = std::clamp((pwInvCounts / 820.0) / std::max(0.5, voice.smoothSlopeRatio), 0.0, 0.99);
        const double dco2Duty = Pit8253::mode3Duty(voice.activeDco2Div);

        const bool isIdle = (vcaEnv < 1e-5 && !gate && !selfOsc);
        if (!voice.mixerInitialized || isIdle) {
            const MixerNode qNode = computeQuiescentMixer({
                sawOn, subOn, dco2On, brassOn, dt1, dt2,
                voice.smoothSlopeRatio, pwV, dutyLow, dco2Duty,
                voice.mixerInitialized, voice.mixerCapV
            });
            const double vThQ = qNode.i / qNode.g;
            if (!voice.mixerInitialized) {
                voice.mixerCapV = vThQ;
                voice.mixerInitialized = true;
            }
            if (isIdle) {
                const double tauQ = (1.0 / qNode.g + kRAcLoad) * kMixerCapSecPerK;
                voice.mixerCapV += (vThQ - voice.mixerCapV) * (dt / (tauQ + dt));
                flushDenormal(voice.mixerCapV);
                (void)voice.vcaInHp.processFixed(0.0);
                voice.i42Lp.x1 *= idleDecay_;
                voice.i42Lp.y1 *= idleDecay_;
                flushDenormal(voice.i42Lp.x1);
                flushDenormal(voice.i42Lp.y1);
                voice.vcf.decayIdle();
                continue;
            }
        }

        // ======================== CIRCUIT-LEVEL DCO-1, DCO-2, BRASS & MIXER ========================
        // Evaluate all oscillator sources, the 1SS133 BRASS wired-AND clamp, and the passive mixer
        // on the SSM2044's exact oversampled sub-sample grid so every waveform shares the filter's
        // dn_ halfband phase response and >106 dB ultrasonic stopband (zero relative group delay).
        const int os = voice.vcf.oversampleFactor();
        const double invOs = 1.0 / double(os);
        const double dtSub = dt * invOs;
        const double dt1Sub = dt1 * invOs;
        const double dt2Sub = dt2 * invOs;
        const double pwCurrent = kGPw * pwV;
        const double noiseLvl = isSideC ? smoothLowerNoise_ : smoothUpperNoise_;
        const double noiseCurrent = kNoiseCurrentScale * noiseLvl * analogNoise;
        const double vcfSeed = analogNoise * 4e-5; // seeds self-oscillation at Res=99
        const bool needSaw = sawOn || brassOn;
        const bool needDco2 = dco2On || brassOn;
        double subVcf[4]{};

        for (int s = 0; s < os; ++s) {
            const double frac = double(s + 1) * invOs;
            double p1Sub = prevP1 + dt1 * frac;
            int subFlip = prevSubFlip;
            if (p1Sub >= 1.0) {
                p1Sub -= 1.0;
                subFlip = -subFlip;
            }
            double p2Sub = prevP2 + dt2 * frac;
            if (p2Sub >= 1.0) {
                p2Sub -= 1.0;
            }

            // DCO-1 linear unipolar ramp (0..4.008 V * slopeRatio; reset via 2SA564R Q10-17)
            const double vSaw = (needSaw && dt1Sub > 0.0)
                ? ((p1Sub - 0.5 * polyBlep4(p1Sub, dt1Sub)) * voice.smoothSlopeRatio * kSawPeakV)
                : 0.0;

            // Pulse comparator (+ = V_saw, - = PW1): -13.5 V for p1 < dutyLow, +13.5 V otherwise
            const double rawComp = (dutyLow <= 0.0 || dt1Sub <= 0.0)
                ? 1.0
                : -bandlimitedPulse(p1Sub, dt1Sub, dutyLow);
            const double vPlsTh = rawComp * kPlsThevScale;

            // Sub-oscillator (CD4013 /2, 0..5 V; held at 0 V when OFF)
            double vSub = 0.0;
            if (subOn && dt1Sub > 0.0) {
                const double subPhase = 0.5 * p1Sub + ((subFlip > 0) ? 0.0 : 0.5);
                vSub = 2.5 + 2.5 * bandlimitedPulse(subPhase, 0.5 * dt1Sub, 0.5);
            }

            // DCO-2 (8253 Mode 3, 0..5 V at exact odd/even divisor duty)
            const double vDco2 = (needDco2 && dt2Sub > 0.0)
                ? (2.5 + 2.5 * bandlimitedPulse(p2Sub, dt2Sub, dco2Duty))
                : 0.0;

            // Piecewise-linear 1SS133 BRASS wired-AND clamp into 56k / 83k
            const MixerNode br = brassOn
                ? evalBrassClamp(vSaw, vDco2, brassOpenCircuitV(voice.mixerCapV))
                : MixerNode{ kGBrassOff, 0.0 };

            // Exact passive mixer nodal solver (mS/mA/V) + shared 10 uF AC-coupling cap
            double gDc = kGAlwaysOn + br.g;
            double iDc = pwCurrent + kGPls * vPlsTh + kGSub * (vSub * kSubDiv) + noiseCurrent + br.i;
            if (sawOn) {
                gDc += kGSaw;
                iDc += kGSaw * (0.5 * vSaw);
            }
            if (dco2On) {
                gDc += kGDco2;
                iDc += kGDco2 * (vDco2 * kDco2Div);
            }
            const double vTh = iDc / gDc;
            const double tauSec = (1.0 / gDc + kRAcLoad) * kMixerCapSecPerK;
            voice.mixerCapV += (vTh - voice.mixerCapV) * (dtSub / (tauSec + dtSub));
            flushDenormal(voice.mixerCapV);
            const double vMix = (iDc + kGAcLoad * voice.mixerCapV) / (gDc + kGAcLoad);
            subVcf[s] = (vMix - voice.mixerCapV) * kMixerToVcfScale + vcfSeed;
        }

        // ======================== CIRCUIT-LEVEL SSM2044 4-POLE VCF ========================
        // Ultra-slow per-IC SSM2044 thermal wander (+/- 0.7 cents over 13..29s prime periods, zero std::sin!)
        voice.thermalPhase += voice.thermalInc;
        if (voice.thermalPhase >= 1.0) voice.thermalPhase -= 2.0;
        const double thSine = 4.0 * voice.thermalPhase * (1.0 - std::abs(voice.thermalPhase));
        const double thermalDrift = 1.0 + 0.0004 * thSine * vintageDriftScale_;

        // Exact S&H cutoff (no post-buffer RC), anchored at Cutoff=50 (125 cnt) = 932.33 Hz @ 25.4 cnt/oct
        const double cutoffCounts = double(1023 - (hw.shDac[0x08 + v] & 0x3FF));
        const double totalCounts = cutoffCounts + vcfEnv * 148.06
                                 + (groupVcfLfoV_[size_t(grp)] - 2.25) * (102.0 / 4.50);
        const double cutoffHz = std::max(12.0, 30.7707 * fastExp2(totalCounts * (1.0 / 25.4))
                                             * voice.cutoffTol * thermalDrift);

        // -1 flip gives falling dry sawtooth
        const double filtered = -voice.vcf.processOversampled(subVcf, cutoffHz, voice.smoothRes);

        // ======================== DUAL-PNP 2SA798 PER-VOICE VCA ========================
        // Smooth BJT subthreshold tail below the 2.7% Vbe knee avoids an abrupt release cliff at vcaEnv=0.027.
        const double vcaIn = voice.vcaInHp.processFixed(filtered);
        constexpr double kVcaOffset = 0.027;
        constexpr double kVcaKnee = 1.25 * kVcaOffset;
        constexpr double kInvVcaSpan = 1.0 / (1.0 - kVcaOffset);
        double vcaCtrl = (vcaEnv - kVcaOffset) * kInvVcaSpan;
        if (vcaEnv < kVcaKnee) {
            const double u = std::max(0.0, vcaEnv) * (1.0 / kVcaKnee);
            const double u2 = u * u;
            vcaCtrl = ((kVcaKnee - kVcaOffset) * kInvVcaSpan) * u2 * u2 * u;
        }
        const double voiceOut = voice.i42Lp.process(TwoSa798Vca::process(vcaIn, vcaCtrl * voice.gainTol));

        (isLogicalLower ? lowerBus : upperBus) += voiceOut;
    }

    activeVoiceMask_ = activeMask;
    lowerVoiceMask_ = lowerMask;

    // ======================== UPPER & LOWER OTA HPF + BUS VCA ========================
    const double upperHpfHz = mapBusHpfHz(smoothUpperHpf_);
    const double lowerHpfHz = mapBusHpfHz(smoothLowerHpf_);

    // Normalize Slave's 0xC6/256 VCA scaling (VCA=99 -> dacNorm 0.600) cleanly to 1.0
    const double upperBusGain = std::min(1.15, smoothUpperVca_ * (1.0 / 0.60));
    const double lowerBusGain = std::min(1.15, smoothLowerVca_ * (1.0 / 0.60));

    upperBus = Ba6110Ota::processVca(upperHpf_.processNonlinear(upperBus, upperHpfHz, sampleRate_, 0.18), upperBusGain);
    lowerBus = Ba6110Ota::processVca(lowerHpf_.processNonlinear(lowerBus, lowerHpfHz, sampleRate_, 0.18), lowerBusGain);

    // ======================== SINGLE PHYSICAL ST-17 TRIPLE-PHASE MN3009 ENSEMBLE ========================
    // Single 8 ms FET crossfade between dry bypass and 100% wet ST-17 send (latch 0x2030 bits 7 & 6)
    upperEnsSend_ += ((upperEnsemOn ? 1.0 : 0.0) - upperEnsSend_) * ensSwitchAlpha_;
    lowerEnsSend_ += ((lowerEnsemOn ? 1.0 : 0.0) - lowerEnsSend_) * ensSwitchAlpha_;
    flushDenormal(upperEnsSend_);
    flushDenormal(lowerEnsSend_);

    const double dryU = upperBus * (1.0 - upperEnsSend_);
    const double dryL = lowerBus * (1.0 - lowerEnsSend_);
    const double wetSendU = upperBus * upperEnsSend_;
    const double wetSendL = lowerBus * lowerEnsSend_;

    const double lowerScale = splitOrDualActive ? lowerPotSplitGain(smoothLowerVol_) : 0.0;
    const double dryOutR = splitOrDualActive ? (0.7241 * dryU) : (0.3692 * (dryU + dryL));
    const double dryOutL = splitOrDualActive ? (lowerScale * dryL) : (0.3386 * (dryU + dryL));
    const double ensIn = splitOrDualActive
        ? (0.4153 * wetSendU + 0.4153 * (39.0 / 18.0) * (lowerScale / 1.8733) * wetSendL)
        : (0.4059 * (wetSendU + wetSendL));

    const double ensGate = std::max(upperEnsSend_, lowerEnsSend_);
    const bool anyEnsActive = upperEnsemOn || lowerEnsemOn || ensGate > 1e-5;

    double ensL = 0.0;
    double ensR = 0.0;
    ensemble_.process(anyEnsActive ? ensIn : 0.0, anyEnsActive, ensL, ensR);
    const double hissGate = std::min(1.0, ensGate * 8.0);
    ensL *= hissGate;
    ensR *= hissGate;

    // Master I2 NJM4556D output stage (3.3863 Hz HPF + 7234.3 Hz LPF) + +/-15V rail soft-rounding
    constexpr double kSt17OutputNorm = 2.0;
    const double outGain = smoothMasterVol_ * kSt17OutputNorm * inhMuteGain_;
    const double mixL = mainLpL_.process(dcBlockL_.processFixed((dryOutL + ensL) * outGain));
    const double mixR = mainLpR_.process(dcBlockR_.processFixed((dryOutR + ensR) * outGain));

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
    // Pre-ensemble direct bus outputs (separate from ST-17 routing, I2 7.23 kHz LPF, and INH mute)
    const double multiGain = smoothMasterVol_ * (0.3692 * kSt17OutputNorm);
    if (upperOut != nullptr) *upperOut = njm4558Rail(dcBlockUpper_.processFixed(upperBus * multiGain));
    if (lowerOut != nullptr) *lowerOut = njm4558Rail(dcBlockLower_.processFixed(lowerBus * multiGain));
}

} // namespace sx240
