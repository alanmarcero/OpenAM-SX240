#include "dsp/AnalogEngine.h"
#include "dsp/BbdEnsemble.h"
#include "dsp/Ssm2044Filter.h"
#include "emu/Pit8253.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <utility>
#include <vector>

using namespace sx240;

static constexpr double kPi = 3.14159265358979323846;
static int gFails = 0;

static void check(bool ok, const char* what) {
    std::printf("  [%s] %s\n", ok ? " ok " : "FAIL", what);
    if (!ok) ++gFails;
}

static double dftMag(const std::vector<float>& x, int start, int N, double hz, double sr) {
    double re = 0.0, im = 0.0, wsum = 0.0;
    double w = 2.0 * kPi * hz / sr;
    for (int i = 0; i < N; ++i) {
        double win = 0.5 * (1.0 - std::cos(2.0 * kPi * i / (N - 1)));
        double v = double(x[start + i]) * win;
        re += v * std::cos(w * i);
        im -= v * std::sin(w * i);
        wsum += win;
    }
    return 2.0 * std::hypot(re, im) / wsum;
}

static void findPeakFreq(const std::vector<float>& x, int start, int N, double fMin, double fMax,
                         double sr, double& outFreq, double& outAmp) {
    double bestF = fMin, bestM = -1.0;
    double step = std::max(1.0, (sr / double(N)) * 0.5);
    for (double f = fMin; f <= fMax; f += step) {
        double m = dftMag(x, start, N, f, sr);
        if (m > bestM) { bestM = m; bestF = f; }
    }
    double lo = std::max(fMin, bestF - step);
    double hi = std::min(fMax, bestF + step);
    for (int iter = 0; iter < 18; ++iter) {
        double m1 = lo + (hi - lo) * 0.381966;
        double m2 = hi - (hi - lo) * 0.381966;
        if (dftMag(x, start, N, m1, sr) > dftMag(x, start, N, m2, sr)) hi = m2;
        else lo = m1;
    }
    outFreq = 0.5 * (lo + hi);
    outAmp = dftMag(x, start, N, outFreq, sr);
}

static VoiceBoardState makeNeutralHw() {
    VoiceBoardState hw{};
    hw.upperPrescaler = 4;
    hw.lowerPrescaler = 4;
    hw.dco1Div.fill(2268); // A4 = 440.92 Hz in 8' (4.000 MHz / 4 / 2268)
    hw.dco2Div.fill(2268);
    hw.upperVcfEgDiv = { 6, 480, 480 };
    hw.lowerVcfEgDiv = { 6, 480, 480 };
    hw.upperVcaEgDiv = { 6, 480, 480 };
    hw.lowerVcaEgDiv = { 6, 480, 480 };
    hw.shDac.fill(1023);
    for (int v = 0; v < 8; ++v) {
        hw.shDac[v] = 552;       // Exact A4 Slope DAC (480 + 72)
        hw.shDac[0x08 + v] = 650; // Wide-open VCF cutoff (373 cnt, clamped to 0.42 * osRate)
    }
    hw.shDac[0x10] = 511; hw.shDac[0x11] = 511; hw.shDac[0x12] = 511; // VCF LFO centered
    hw.shDac[0x1B] = 3;   hw.shDac[0x1C] = 3;                         // Sub OFF (active high!)
    hw.shDac[0x23] = 975; hw.shDac[0x24] = 975; hw.shDac[0x25] = 975; // Res = 0
    hw.shDac[0x26] = 3;   hw.shDac[0x27] = 3;   hw.shDac[0x28] = 3;   // VCA sustain = 1.0
    hw.shDac[0x2D] = 411; hw.shDac[0x2E] = 411;                       // Bus VCA = 99 (1.0)
    hw.latch2030 = 0x00; // Ensembles OFF
    hw.latch2038 = 0x00; // DCO-2 OFF
    hw.gateLatch = 0x01; // Voice 0 gated
    return hw;
}

static void measureEngineRms(AnalogEngine& eng, const VoiceBoardState& hw, int nWarm, int nMeas,
                             double& rmsL, double& rmsR) {
    for (int i = 0; i < nWarm; ++i) {
        float l = 0.0f, r = 0.0f;
        eng.processSample(hw, l, r);
    }
    double sumL = 0.0, sumR = 0.0;
    for (int i = 0; i < nMeas; ++i) {
        float l = 0.0f, r = 0.0f;
        eng.processSample(hw, l, r);
        sumL += double(l) * l;
        sumR += double(r) * r;
    }
    rmsL = std::sqrt(sumL / double(std::max(1, nMeas)));
    rmsR = std::sqrt(sumR / double(std::max(1, nMeas)));
}

static double sampleSkewness(const std::vector<double>& x) {
    if (x.empty()) return 0.0;
    const double n = double(x.size());
    double mean = 0.0;
    for (double v : x) mean += v;
    mean /= n;
    double m2 = 0.0, m3 = 0.0;
    for (double v : x) {
        const double d = v - mean;
        const double d2 = d * d;
        m2 += d2;
        m3 += d2 * d;
    }
    const double sd = std::sqrt(m2 / n);
    if (sd < 1e-12) return 0.0;
    return (m3 / n) / (sd * sd * sd);
}

int main() {
    std::printf("=== SX-240 Circuit-Level Analog DSP Verification ===\n");

    // -------------------------------------------------------------------------
    // 1. SSM2044 (US Patent 4,404,529) Self-Oscillation, Tracking, Slope & THD
    // -------------------------------------------------------------------------
    {
        Ssm2044Filter flt;
        const double sr = 48000.0;
        flt.setSampleRate(sr);

        // Res=98 (k=3.92) must remain dead silent under thermal noise seeding
        uint32_t rng = 0xCAFEBABEu;
        double max392 = 0.0;
        for (int i = 0; i < 48000; ++i) {
            rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
            double n = double(int32_t(rng)) * (2e-5 / 2147483648.0);
            double y = flt.process(n, 440.0, 3.92);
            if (i > 12000) max392 = std::max(max392, std::abs(y));
        }
        double db392 = 20.0 * std::log10(std::max(1e-12, max392));
        std::printf("    SSM2044 k=3.92 (Res=98) noise peak = %.1f dBFS\n", db392);
        check(db392 < -70.0, "SSM2044 at Res=98 (k=3.92) does not self-oscillate (< -70 dBFS)");

        // Res=99 (k=4.85) tracks 5 octaves (C3..C8) within +/- 2 cents, +/- 0.5 dB, < 0.5% THD
        const double freqs[] = { 130.813, 261.626, 440.0, 1046.502, 2093.005, 4186.009 };
        double maxCentErr = 0.0, maxThd = 0.0;
        double minAmp = 1e9, maxAmp = 0.0;
        for (double fc : freqs) {
            flt.reset();
            int N = 36000;
            std::vector<float> buf(N);
            for (int i = 0; i < N; ++i) {
                rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
                double n = double(int32_t(rng)) * (4e-5 / 2147483648.0);
                buf[i] = float(flt.process(n, fc, 4.85));
            }
            double fm = 0.0, a1 = 0.0;
            findPeakFreq(buf, 24000, 8192, fc * 0.85, fc * 1.15, sr, fm, a1);
            double a2 = dftMag(buf, 24000, 8192, fm * 2.0, sr);
            double a3 = dftMag(buf, 24000, 8192, fm * 3.0, sr);
            double thd = 100.0 * std::hypot(a2, a3) / std::max(1e-9, a1);
            maxCentErr = std::max(maxCentErr, std::abs(1200.0 * std::log2(fm / fc)));
            maxThd = std::max(maxThd, thd);
            minAmp = std::min(minAmp, a1);
            maxAmp = std::max(maxAmp, a1);
        }
        double ampSpreadDb = 20.0 * std::log10(maxAmp / std::max(1e-9, minAmp));
        std::printf("    SSM2044 Res=99 5-oct tracking: maxErr=%.2f ct, ampSpread=%.2f dB, maxTHD=%.2f%%\n",
                    maxCentErr, ampSpreadDb, maxThd);
        check(maxCentErr < 2.0, "SSM2044 self-oscillation tracks 1.000 V/oct within +/- 2 cents across 5 octaves");
        check(ampSpreadDb < 0.5 && maxThd < 0.5, "SSM2044 self-oscillation sine is amplitude-flat (< 0.5 dB) & pure (< 0.5% THD)");

        // Exact 4-pole -24 dB/oct transfer function at fc = 1000 Hz, k = 0 & authentic passband drop at k = 3.92
        auto probeDb = [&](double fp, double k) {
            Ssm2044Filter f;
            f.setSampleRate(sr);
            std::vector<float> b(9600);
            for (int i = 0; i < 9600; ++i) {
                b[i] = float(f.process(0.05 * std::sin(2.0 * kPi * fp * i / sr), 1000.0, k));
            }
            return 20.0 * std::log10(std::max(1e-9, dftMag(b, 4800, 4096, fp, sr) / 0.05));
        };
        double db100_0   = probeDb(100.0, 0.0);
        double db1000_0  = probeDb(1000.0, 0.0);
        double db2000_0  = probeDb(2000.0, 0.0);
        double db4000_0  = probeDb(4000.0, 0.0);
        double db100_hi  = probeDb(100.0, 3.92);
        double db1000_hi = probeDb(1000.0, 3.92);
        std::printf("    SSM2044 fc=1kHz k=0: 100Hz=%.1fdB 1kHz=%.1fdB 2kHz=%.1fdB 4kHz=%.1fdB | k=3.92: 100Hz=%.1fdB 1kHz=%+.1fdB\n",
                    db100_0, db1000_0, db2000_0, db4000_0, db100_hi, db1000_hi);
        check(std::abs(db1000_0 - (-12.04)) < 0.5 && (db2000_0 - db4000_0) > 20.5,
              "SSM2044 exhibits exact 4-pole -12 dB at fc and -24 dB/oct stopband rolloff");
        check((db100_0 - db100_hi) > 12.0 && db100_hi < -12.5 && db1000_hi > 9.0,
              "SSM2044 exhibits authentic unboosted passband bass attenuation (> 12 dB) & strong resonant peak");

        // Multi-sample-rate invariance (44.1 kHz & 96 kHz)
        bool srOk = true;
        for (double testSr : { 44100.0, 96000.0 }) {
            Ssm2044Filter fsr;
            fsr.setSampleRate(testSr);
            int Ns = int(testSr * 0.5);
            std::vector<float> b(Ns);
            for (int i = 0; i < Ns; ++i) {
                rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
                double n = double(int32_t(rng)) * (4e-5 / 2147483648.0);
                b[i] = float(fsr.process(n, 440.0, 4.85));
            }
            double fm = 0.0, am = 0.0;
            findPeakFreq(b, Ns / 2, std::min(8192, Ns / 2), 410.0, 470.0, testSr, fm, am);
            if (std::abs(1200.0 * std::log2(fm / 440.0)) > 1.5) srOk = false;
        }
        check(srOk, "SSM2044 self-oscillation pitch is invariant across 44.1 kHz, 48 kHz, and 96 kHz (< +/- 1.5 ct)");

        // Verify 100% clickless cutoff sweep across 5..9 kHz under uniform 4x oversampling (no 7 kHz boundary)
        Ssm2044Filter fSw;
        fSw.setSampleRate(sr);
        double maxJump = 0.0, prevY = 0.0;
        for (int i = 0; i < 4800; ++i) {
            double fc = 5000.0 + 4000.0 * (double(i) / 4800.0);
            double s = 0.4 * std::sin(2.0 * kPi * 440.0 * i / sr);
            double y = fSw.process(s, fc, 3.2);
            if (i > 100) maxJump = std::max(maxJump, std::abs(y - prevY));
            prevY = y;
        }
        std::printf("    SSM2044 5kHz->9kHz sweep (k=3.2) max sample-to-sample delta = %.4f\n", maxJump);
        check(maxJump < 0.05, "SSM2044 uniform 4x oversampling sweeps 5..9 kHz clicklessly (no 7 kHz crossover)");

        // Verify zero wake-from-idle DC step & unconditionally stable Newton solver under extreme overdrive/FM
        bool stabOk = true;
        double maxWakeDc = 0.0;
        uint32_t rngT = 0xDEADBEEFu;
        for (double srT : { 44100.0, 48000.0, 96000.0, 192000.0 }) {
            Ssm2044Filter fT;
            fT.setSampleRate(srT);
            fT.setChipFingerprint(0.012, 1.008);
            // Cold wake sample #0 on silence must have ZERO DC step!
            maxWakeDc = std::max(maxWakeDc, std::abs(fT.process(0.0, 1000.0, 0.0)));
            for (int i = 0; i < 8000; ++i) {
                rngT ^= rngT << 13; rngT ^= rngT >> 17; rngT ^= rngT << 5;
                double u = 5.0 * (double(int32_t(rngT)) / 2147483648.0);
                double fc = 20.0 * std::pow(1000.0, 0.5 + 0.5 * std::sin(i * 0.04));
                double k = 2.4 + 2.45 * std::sin(i * 0.02);
                double y = fT.process(u, fc, k);
                if (!std::isfinite(y) || std::abs(y) > 25.0) stabOk = false;
            }
            const int idleSteps = int(srT * 0.15);
            for (int i = 0; i < idleSteps; ++i) fT.decayIdle();
            maxWakeDc = std::max(maxWakeDc, std::abs(fT.process(0.0, 1000.0, 3.5)));
        }
        std::printf("    SSM2044 wake-from-idle DC step = %.2e, 44.1..192kHz overdrive/FM stable = %s\n",
                    maxWakeDc, stabOk ? "YES" : "NO");
        check(maxWakeDc < 1e-12 && stabOk,
              "SSM2044 quiescent-zeroed diff-pair has zero wake DC step & stays stable under extreme overdrive/FM");

        // Cutoff fc = 30 kHz not clamped to 21 kHz, 7 kHz HF continuity, continuous k=4, & SR-independent decayIdle
        auto probeSsm = [&](double fp, double fc, double k, double qTrim = 1.0) {
            Ssm2044Filter f;
            f.setSampleRate(sr);
            f.setChipFingerprint(0.0, qTrim);
            std::vector<float> b(9600);
            for (int i = 0; i < 9600; ++i) {
                b[i] = float(f.process(0.05 * std::sin(2.0 * kPi * fp * i / sr), fc, k));
            }
            return 20.0 * std::log10(std::max(1e-9, dftMag(b, 4800, 4096, fp, sr) / 0.05));
        };
        const double db21k = probeSsm(15000.0, 21000.0, 0.0);
        const double db30k = probeSsm(15000.0, 30000.0, 0.0);
        check((db30k - db21k) > 2.5, "SSM2044 fc = 30 kHz is not clamped to 21 kHz (+3.5 dB at 15 kHz)");

        const double hfDiff10k = std::abs(probeSsm(10000.0, 7005.0, 0.0) - probeSsm(10000.0, 6995.0, 0.0));
        const double hfDiff6k  = std::abs(probeSsm(6000.0, 7005.0, 2.0) - probeSsm(6000.0, 6995.0, 2.0));
        check(hfDiff10k < 0.15 && hfDiff6k < 0.25,
              "SSM2044 response is continuous across 7 kHz with high-frequency (6 kHz / 10 kHz) inputs");

        // With qTrim = 0.990, both k = 3.999 and 4.001 stay below kEff = 4.0 (no discontinuity at k = 4)
        const double kDiff4 = std::abs(probeSsm(200.0, 1000.0, 4.001, 0.990) - probeSsm(200.0, 1000.0, 3.999, 0.990));
        check(kDiff4 < 0.02, "SSM2044 resonance kEff = k * qTrim has no discontinuity across k = 4.0");

        auto decayAtSr = [](double testSr) {
            Ssm2044Filter f;
            f.setSampleRate(testSr);
            f.setChipFingerprint(0.0, 1.0);
            for (int i = 0; i < int(testSr * 0.02); ++i) f.process(1.0, 1000.0, 0.0);
            for (int i = 0; i < int(testSr * 0.01); ++i) f.decayIdle();
            return std::abs(f.process(0.0, 1000.0, 0.0));
        };
        const double dec48 = decayAtSr(48000.0);
        const double dec96 = decayAtSr(96000.0);
        check(dec48 > 0.01 && dec48 < 0.04 && std::abs(dec48 / std::max(1e-12, dec96) - 1.0) < 0.15,
              "SSM2044 decayIdle() decays at sample-rate-independent 2.6 ms tau (48 kHz vs 96 kHz)");
    }

    // -------------------------------------------------------------------------
    // 2. ROHM BA6110 OTA & ZDF 1-Pole OTA High-Pass Filter
    // -------------------------------------------------------------------------
    {
        double cleanGain = Ba6110Ota::processVca(0.20, 1.0) / 0.20;
        double out2      = Ba6110Ota::processVca(2.0, 1.0);
        double out5      = Ba6110Ota::processVca(5.0, 1.0);
        double out10     = Ba6110Ota::processVca(10.0, 1.0);
        std::printf("    ROHM BA6110 OTA: cleanGain=%.6f | out(2)=%.3f out(5)=%.3f out(10)=%.3f\n",
                    cleanGain, out2, out5, out10);
        check(cleanGain > 0.999 && cleanGain <= 1.0 && out2 > 1.5 && out5 > out2 && out10 > out5 && out10 < 3.0,
              "ROHM BA6110 diode-linearized OTA is ultra-linear at nominal level & strictly monotonic into soft-limit");

        OtaHighPassFilter hpf;
        std::vector<float> b(9600);
        for (int i = 0; i < 9600; ++i) {
            b[i] = float(hpf.process(std::sin(2.0 * kPi * 500.0 * i / 48000.0), 500.0, 48000.0));
        }
        double hpfDb = 20.0 * std::log10(dftMag(b, 4800, 4096, 500.0, 48000.0));
        std::printf("    ZDF OTA HPF at fc=500Hz: %.2f dB (expect -3.01 dB)\n", hpfDb);
        check(std::abs(hpfDb - (-3.01)) < 0.25, "ZDF OTA HPF hits exact -3.01 dB corner frequency");

        // True bypass at fc = 0 (linear & nonlinear), no 0.25 Hz quantization, & 3.3863 Hz not clamped to 8 Hz
        for (int i = 0; i < 200; ++i) hpf.process(1.0, 500.0, 48000.0);
        const double bypLin = hpf.process(0.75, 0.0, 48000.0);
        OtaHighPassFilter hpfNl;
        for (int i = 0; i < 200; ++i) hpfNl.processNonlinear(1.0, 500.0, 48000.0, 0.18);
        const double bypNl = hpfNl.processNonlinear(0.75, 0.0, 48000.0, 0.18);
        OtaHighPassFilter hA, hB;
        for (int i = 0; i < 100; ++i) {
            const double s = std::sin(2.0 * kPi * 500.0 * i / 48000.0);
            hA.process(s, 500.0, 48000.0);
            hB.process(s, 500.0, 48000.0);
        }
        const bool fineQuant = hA.process(0.5, 500.0, 48000.0) != hB.process(0.5, 500.1, 48000.0);
        check(bypLin == 0.75 && bypNl == 0.75 && fineQuant,
              "OtaHighPassFilter performs true bypass at fc = 0 and updates without 0.25 Hz quantization");

        OtaHighPassFilter hpfDc;
        hpfDc.setFixedCutoff(3.3863, 48000.0);
        constexpr int kDcCycles = 56700; // ~4 cycles of 3.3863 Hz @ 48 kHz
        std::vector<float> bDc(kDcCycles * 2);
        for (int i = 0; i < kDcCycles * 2; ++i) {
            bDc[i] = float(hpfDc.processFixed(std::sin(2.0 * kPi * 3.3863 * i / 48000.0)));
        }
        const double dcDb = 20.0 * std::log10(dftMag(bDc, kDcCycles, kDcCycles, 3.3863, 48000.0));
        check(std::abs(dcDb - (-3.01)) < 0.35, "OtaHighPassFilter setFixedCutoff(3.3863 Hz) is not clamped to 8 Hz");

        // Dual-PNP 2SA798 differential per-voice VCA monotonic pure-tanh saturation & odd symmetry
        const double vcaLin = TwoSa798Vca::process(0.1, 1.0) / 0.1;
        const double vca1 = TwoSa798Vca::process(1.0, 1.0);
        const double vca4 = TwoSa798Vca::process(4.0, 1.0);
        const double vca10 = TwoSa798Vca::process(10.0, 1.0);
        const double vca40 = TwoSa798Vca::process(40.0, 1.0);
        const bool vcaOdd = std::abs(TwoSa798Vca::process(-2.5, 0.7) + TwoSa798Vca::process(2.5, 0.7)) < 1e-12;
        check(vcaLin > 0.999 && vcaLin <= 1.0 && vca1 > 0.0 && vca4 > vca1 && vca10 > vca4
                  && vca40 > vca10 && vca40 <= 4.0 && vcaOdd && TwoSa798Vca::process(2.0, 0.0) == 0.0,
              "TwoSa798Vca is linear at nominal level, strictly monotonic into saturation, and odd-symmetric");
    }

    // -------------------------------------------------------------------------
    // 3. ST-17 Triple-Phase 3x MN3009 BBD + Signetics NE571 Compander Ensemble
    // -------------------------------------------------------------------------
    {
        static_assert(BbdEnsemble::kStages == 128);
        check(BbdEnsemble::kStages == 128, "BbdEnsemble uses exact 128-stage MN3009 2-phase delay (128 / f_clk)");

        BbdEnsemble ens;
        ens.setSampleRate(48000.0);

        // Unity gain across 24 dB dynamic range & stereo balance (measured over ~2 full 0.6583 Hz LFO cycles)
        bool unityOk = true, balOk = true, corrOk = true;
        double worstLr = 0.0, avgCorr = 0.0;
        for (double amp : { 0.03, 0.12, 0.25, 0.50 }) {
            ens.reset();
            double sDry = 0, sL = 0, sR = 0, sLR = 0;
            const int nWarm = 24000;
            const int nMeas = 145455; // Exact 2.00 periods of 0.66 Hz slow LFO @ 48 kHz
            for (int i = 0; i < nWarm + nMeas; ++i) {
                double s = amp * std::sin(2.0 * kPi * 1000.0 * i / 48000.0);
                double l = 0, r = 0;
                ens.process(s, true, l, r);
                if (i >= nWarm) { sDry += s*s; sL += l*l; sR += r*r; sLR += l*r; }
            }
            double gainDb = 10.0 * std::log10(0.5 * (sL + sR) / sDry);
            double lrDb   = 10.0 * std::log10(sL / std::max(1e-12, sR));
            double corr   = sLR / std::max(1e-12, std::sqrt(sL * sR));
            worstLr = std::max(worstLr, std::abs(lrDb));
            avgCorr += 0.25 * corr;
            if (std::abs(gainDb) > 1.0) unityOk = false;
            if (std::abs(lrDb) > 0.35) balOk = false;
            if (corr > 0.85 || corr < -0.5) corrOk = false;
        }
        std::printf("    ST-17 stereo matrix (2x LFO cycles @ 1kHz): worst|L/R|=%.2f dB, avgCorr=%+.3f\n", worstLr, avgCorr);
        check(unityOk, "ST-17 NE571 compander + 3x MN3009 maintains unity gain (+/- 1.0 dB) across 24 dB range");
        check(balOk && corrOk, "ST-17 stereo matrix (L=B+C, R=A+B) maintains < 0.35 dB L/R balance & wide stereo decorrelation");

        // Clock aliasing cleanliness + 4-pole ~19 kHz ST-17 LPF & 49.5 Hz / 28.5 Hz HPF rolloff
        ens.reset();
        std::vector<float> b3k(48000);
        for (int i = 0; i < 48000; ++i) {
            double s = 0.20 * std::sin(2.0 * kPi * 3000.0 * i / 48000.0);
            double l = 0, r = 0;
            ens.process(s, true, l, r);
            b3k[i] = float(l);
        }
        double main3k = dftMag(b3k, 16384, 16384, 3000.0, 48000.0);
        // Probe worst out-of-band clock-alias frequency away from 3 kHz +/- 400 Hz & harmonics
        double worstSpur = 0.0;
        for (double f = 500.0; f < 18000.0; f += 173.0) {
            if (std::abs(f - 3000.0) < 400.0 || std::abs(f - 6000.0) < 400.0 || std::abs(f - 9000.0) < 400.0) continue;
            worstSpur = std::max(worstSpur, dftMag(b3k, 16384, 16384, f, 48000.0));
        }
        double spurDbc = 20.0 * std::log10(std::max(1e-12, worstSpur) / std::max(1e-9, main3k));

        auto probeBbdDb = [](double testSr, double freqHz, double amp, int nWarm, int nMeas) {
            BbdEnsemble e;
            e.setSampleRate(testSr);
            double sumSq = 0.0;
            for (int i = 0; i < nWarm + nMeas; ++i) {
                const double s = amp * std::sin(2.0 * kPi * freqHz * i / testSr);
                double l = 0.0, r = 0.0;
                e.process(s, true, l, r);
                if (i >= nWarm) sumSq += l * l;
            }
            return 10.0 * std::log10(std::max(1e-18, sumSq / double(nMeas)) / (amp * amp * 0.5));
        };
        // Measure 10/19 kHz at 96 kHz (2x OS = 192 kHz LPF) & amp = 0.03 (below NE571 idle floor, pure LPF gain)
        const double db10k = probeBbdDb(96000.0, 10000.0, 0.03, 24000, 72000);
        const double db15k44 = probeBbdDb(44100.0, 15000.0, 0.03, 12000, 67000);
        const double db19k = probeBbdDb(96000.0, 19000.0, 0.03, 24000, 72000);
        const double db40  = probeBbdDb(48000.0, 40.0, 0.20, 16000, 48000);
        const double db40Lin = probeBbdDb(48000.0, 40.0, 0.03, 16000, 48000);
        std::printf("    ST-17 BBD: 3kHz spur=%.1f dBc, 10kHz=%.1f dB, 15kHz@44.1k=%.1f dB, 19kHz=%.1f dB, 40Hz=%.1f dB (lin %.1f dB)\n",
                    spurDbc, db10k, db15k44, db19k, db40, db40Lin);
        check(spurDbc < -60.0, "ST-17 4x boxcar-integrated MN3009 crushes clock aliasing spurs below -60 dBc");
        check(db10k > -3.0 && db15k44 > -3.0 && db19k < db10k - 3.0 && db40 < -6.0 && db40Lin < -3.5,
              "ST-17 4-pole ~19 kHz LPF passes 10 kHz & 15 kHz @ 44.1 kHz, rolls off 19 kHz, & HPFs attenuate 40 Hz");

        // Idle: disabled is strictly 0.0; enabled carries subtle companded MN3009 hiss floor (-95..-60 dBFS)
        ens.reset();
        double offPk = 0.0, onSumSq = 0.0;
        for (int i = 0; i < 4000; ++i) {
            double l = 0.0, r = 0.0;
            ens.process(0.0, false, l, r);
            offPk = std::max({ offPk, std::abs(l), std::abs(r) });
        }
        for (int i = 0; i < 24000; ++i) {
            double l = 0.0, r = 0.0;
            ens.process(0.0, true, l, r);
            if (i >= 4000) onSumSq += 0.5 * (l * l + r * r);
        }
        const double hissDb = 10.0 * std::log10(std::max(1e-18, onSumSq / 20000.0));
        std::printf("    ST-17 idle: offPk=%.1e, onHissRms=%.1f dBFS\n", offPk, hissDb);
        check(offPk == 0.0 && hissDb > -95.0 && hissDb < -60.0,
              "ST-17 is strictly 0.0 when disabled and emits subtle MN3009 hiss (-95..-60 dBFS) when enabled");

        // Stale-bucket flush check: loud audio -> bypass -> re-engage on silence stays at hiss floor (< 1e-3)
        ens.reset();
        for (int i = 0; i < 4000; ++i) { double l = 0, r = 0; ens.process(0.8 * std::sin(0.1 * i), true, l, r); }
        for (int i = 0; i < 6000; ++i) { double l = 0, r = 0; ens.process(0.0, false, l, r); }
        double stalePk = 0.0;
        for (int i = 0; i < 4000; ++i) {
            double l = 0, r = 0;
            ens.process(0.0, true, l, r);
            stalePk = std::max({ stalePk, std::abs(l), std::abs(r) });
        }
        check(stalePk < 1e-3, "ST-17 BBD flushes stale delay buckets on bypass so re-engaging stays at hiss floor");

        // 100% wet (zero dry bleed), -1 polarity inversion, L=-(B+C) vs R=-(A+B) lag, & ~1.8 ms LFO delay sweep
        auto probePulse = [](BbdEnsemble& e, std::vector<double>& pL, std::vector<double>& pR) {
            pL.assign(300, 0.0);
            pR.assign(300, 0.0);
            for (int i = 0; i < 300; ++i) {
                e.process(i < 4 ? 0.15 : 0.0, true, pL[i], pR[i]);
            }
        };
        auto findMinInMs = [](const std::vector<double>& x, double t0, double t1, double& outVal) {
            const int i0 = int(t0 * 48.0), i1 = std::min(int(x.size()), int(t1 * 48.0));
            int best = i0;
            outVal = 1e9;
            for (int i = i0; i < i1; ++i) {
                if (x[i] < outVal) { outVal = x[i]; best = i; }
            }
            return double(best) / 48.0;
        };
        auto negCentroidMs = [](const std::vector<double>& x, double t0, double t1) {
            const int i0 = int(t0 * 48.0), i1 = std::min(int(x.size()), int(t1 * 48.0));
            double num = 0.0, den = 0.0;
            for (int i = i0; i < i1; ++i) {
                const double w = std::max(0.0, -x[i]);
                const double w2 = w * w;
                num += w2 * (double(i) / 48.0);
                den += w2;
            }
            return den > 1e-12 ? num / den : 0.0;
        };
        ens.reset();
        std::vector<double> pL, pR;
        probePulse(ens, pL, pR);
        double dryBleedPk = 0.0, rInCWin = 0.0;
        for (int i = 0; i < 34; ++i) dryBleedPk = std::max({ dryBleedPk, std::abs(pL[i]), std::abs(pR[i]) });
        for (int i = int(0.8 * 48.0); i < int(1.6 * 48.0); ++i) rInCWin = std::max(rInCWin, std::abs(pR[i]));
        double valC = 0.0, valA = 0.0, valBL = 0.0, valBR = 0.0;
        const double tC = findMinInMs(pL, 0.8, 1.7, valC);
        const double tA = findMinInMs(pR, 1.75, 2.50, valA);
        const double tBL = findMinInMs(pL, 2.50, 3.25, valBL);
        const double tBR = findMinInMs(pR, 2.50, 3.25, valBR);
        const double lrLag0 = negCentroidMs(pR, 0.8, 3.3) - negCentroidMs(pL, 0.8, 3.3);
        check(dryBleedPk < 1e-3 && valC < -0.02 && valA < -0.02 && valBL < -0.02 && valBR < -0.02
                  && rInCWin < 0.01 && tA > tC && (tA - tC) < 1.5 && std::abs(tBL - tBR) < 0.15
                  && lrLag0 > 0.0 && lrLag0 <= 1.75,
              "ST-17 is 100% wet with -1 polarity and L=-(B+C) / R=-(A+B) ordering (lag in [0, 1.75] ms)");

        // Sweep across 1 full 0.6583 Hz cycle via bypassed intervals (confirms ~1.8 ms span & LFO keeps running)
        double minDelayMs = 1e9, maxDelayMs = 0.0;
        ens.reset();
        for (int step = 0; step < 16; ++step) {
            if (step > 0) {
                for (int i = 0; i < 4560; ++i) { double l = 0.0, r = 0.0; ens.process(0.0, false, l, r); }
            }
            probePulse(ens, pL, pR);
            for (int i = int(0.8 * 48.0); i < int(3.4 * 48.0); ++i) {
                if (pL[i] < -0.02 || pR[i] < -0.02) {
                    const double tMs = double(i) / 48.0;
                    minDelayMs = std::min(minDelayMs, tMs);
                    maxDelayMs = std::max(maxDelayMs, tMs);
                }
            }
        }
        const double sweepSpanMs = maxDelayMs - minDelayMs;
        // Quarter-cycle (0.3798 s) check: slow trapezoid (+h3) + fast mix sends A to ~2.73 ms while L drops
        ens.reset();
        for (int i = 0; i < 18230; ++i) { double l = 0.0, r = 0.0; ens.process(0.0, false, l, r); }
        probePulse(ens, pL, pR);
        double valAQ = 0.0, valLQ = 0.0;
        const double tAQ = findMinInMs(pR, 2.40, 3.25, valAQ);
        const double tLQ = findMinInMs(pL, 1.25, 2.00, valLQ);
        const double lrLagQ = std::abs(negCentroidMs(pR, 0.8, 3.3) - negCentroidMs(pL, 0.8, 3.3));
        std::printf("    ST-17 sweep: min=%.2f ms max=%.2f ms span=%.2f ms (tC=%.2f tA=%.2f tAQ=%.2f tLQ=%.2f)\n",
                    minDelayMs, maxDelayMs, sweepSpanMs, tC, tA, tAQ, tLQ);
        check(minDelayMs > 0.9 && minDelayMs < 1.6 && maxDelayMs > 2.4 && maxDelayMs < 3.5
                  && sweepSpanMs > 1.2 && sweepSpanMs < 2.2
                  && valAQ < -0.02 && valLQ < -0.02 && tAQ > tLQ && lrLagQ <= 1.75,
              "ST-17 LFO sweeps MN3009 delay across ~1.8 ms range and keeps running while bypassed");

        // NE571 33 ms compander settling: loud step recovers over ~33 ms vs linear baseline below idle floor
        auto companderRatio = [](double amp) {
            BbdEnsemble e;
            e.setSampleRate(48000.0);
            double sEarly = 0.0, sLate = 0.0;
            for (int i = 0; i < 12000; ++i) {
                double l = 0.0, r = 0.0;
                e.process(amp * std::sin(2.0 * kPi * 150.0 * i / 48000.0), true, l, r);
                const double p = l * l + r * r;
                if (i >= 160 && i < 480) sEarly += p; // 3.3..10.0 ms (1 full 150 Hz cycle past ~2.9 ms BBD delay)
                if (i >= 7200) sLate += p;
            }
            return std::sqrt((sLate / 4800.0) / std::max(1e-18, sEarly / 320.0));
        };
        const double compHi = companderRatio(1.0);
        const double compLo = companderRatio(0.03);
        std::printf("    ST-17 NE571 compander: late/early(1.0)=%.4f vs (0.03)=%.4f (ratio=%.3f)\n",
                    compHi, compLo, compHi / std::max(1e-9, compLo));
        check(compHi > compLo * 1.07,
              "ST-17 NE571 compander engages and settles on its 33 ms RC time constant");
    }

    // -------------------------------------------------------------------------
    // 4. Full AnalogEngine: Comparator PW=0/OFF, Switched-Resistor EG, BRASS, Noise
    // -------------------------------------------------------------------------
    {
        AnalogEngine eng;
        eng.setSampleRate(48000.0);

        // 4a) PW=0 (shDac[0x20] = 613) @ 4.000 MHz (440.92 Hz; slopeRatio = 0.9979 -> dutyLow = 0.5010, H2 ~ -49.7 dBc)
        VoiceBoardState hw = makeNeutralHw();
        hw.shDac[0x20] = 613; // PW = 0 exact midpoint
        std::vector<float> buf(16384);
        for (int i = 0; i < 16384; ++i) { float l = 0, r = 0; eng.processSample(hw, l, r); buf[i] = l; }
        double pkF = 0.0, pkA = 0.0;
        findPeakFreq(buf, 6000, 8192, 435.0, 446.0, 48000.0, pkF, pkA);
        double h1 = dftMag(buf, 6000, 8192, 440.9171, 48000.0);
        double h2 = dftMag(buf, 6000, 8192, 881.8342, 48000.0);
        double h3 = dftMag(buf, 6000, 8192, 1322.7513, 48000.0);
        double h2db = 20.0 * std::log10(std::max(1e-9, h2 / std::max(1e-9, h1)));
        double h3db = 20.0 * std::log10(std::max(1e-9, h3 / std::max(1e-9, h1)));
        std::printf("    DCO-1 Comparator PW=0 (shDac=613): f1=%.2f Hz, H2=%.1f dBc, H3=%.1f dBc\n", pkF, h2db, h3db);
        check(std::abs(pkF - 440.9171) < 0.5 && h2db < -44.0 && std::abs(h3db - (-9.54)) < 1.2,
              "DCO-1 PW=0 locks to 4.000 MHz (440.92 Hz) and yields hollow square (H2 < -44 dBc, H3 ~ -9.5 dBc)");

        // 4b) Pulse=OFF (shDac[0x20] = 1023) -> zero leakage (< -80 dBFS) & clean PW=98 transition
        eng.reset();
        hw.shDac[0x20] = 1023;
        double leakPk = 0.0;
        for (int i = 0; i < 12000; ++i) {
            float l = 0, r = 0;
            eng.processSample(hw, l, r);
            if (i >= 4000) leakPk = std::max(leakPk, double(std::abs(l)));
        }
        double leakDb = 20.0 * std::log10(std::max(1e-12, leakPk));
        std::printf("    All OSC OFF (Pulse=OFF, shDac=1023): peak = %.1f dBFS\n", leakDb);
        check(leakDb < -80.0, "DCO-1 comparator pinned at +1.0 rail (Pulse=OFF) leaks < -80 dBFS after AC cap");

        // 4c) Switched-Resistor EG (3.3k + 1 CD4066B = 0.3425 ms/div): exact 164.4 ms decay at div=480,
        //     and ~22.4 s hold at div=65536 (param=99)
        bool egSrOk = true;
        for (double sr : { 44100.0, 96000.0 }) {
            eng.setSampleRate(sr);
            VoiceBoardState hwe = makeNeutralHw();
            hwe.shDac[0x26] = 1023; // Sustain = 0
            hwe.upperVcaEgDiv = { 6, 480, 480 };
            int tPeak = -1, tDec = -1;
            double pkE = 0.0; bool past = false;
            for (int i = 0; i < int(sr * 1.0); ++i) {
                float l = 0, r = 0;
                eng.processSample(hwe, l, r);
                double e = eng.voiceEnvLevel(0);
                if (!past) {
                    if (e >= pkE) { pkE = e; tPeak = i; }
                    else if (pkE > 0.95 && e < pkE - 0.002) past = true;
                } else if (tDec < 0 && e <= 0.3679) { tDec = i - tPeak; break; }
            }
            double decMs = 1000.0 * tDec / sr;
            if (std::abs(decMs - 164.4) > 8.0) egSrOk = false;
        }
        check(egSrOk, "Switched-Resistor EG hits 164.4 ms decay tau at div=480 across 44.1 kHz & 96 kHz");

        eng.setSampleRate(48000.0);
        VoiceBoardState hwLong = makeNeutralHw();
        hwLong.shDac[0x26] = 1023;
        hwLong.upperVcaEgDiv = { 6, 65536, 65536 }; // param=99 (8253 0x0000 wrap!)
        for (int i = 0; i < 48000 * 5; ++i) { float l = 0, r = 0; eng.processSample(hwLong, l, r); }
        double envAfter5s = eng.voiceEnvLevel(0);
        std::printf("    Switched-Resistor EG param=99 (div=65536): env after 5.0s = %.3f (expect ~0.80)\n", envAfter5s);
        check(envAfter5s > 0.70 && envAfter5s < 0.88,
              "Switched-Resistor EG honors 8253 65536 wrap at param=99 (~22.4 s glacial hold)");

        // 4d) BRASS 4x-OS 1SS133 wired-AND active with DCO-2 direct switch OFF
        eng.reset();
        VoiceBoardState hwBrs = makeNeutralHw();
        hwBrs.shDac[0x1D] = 3;    // BRASS ON
        hwBrs.latch2038 = 0x00;   // DCO-2 direct OFF
        hwBrs.dco2Div.fill(756);  // 3x frequency (VIBES/CHIME +19 semi!)
        double sumSq = 0.0, sumDc = 0.0;
        for (int i = 0; i < 24576; ++i) {
            float l = 0, r = 0;
            eng.processSample(hwBrs, l, r);
            if (i >= 12288) { sumSq += l * l; sumDc += l; }
        }
        double brsRms = std::sqrt(sumSq / 12288.0);
        double brsDc  = std::abs(sumDc / 12288.0);
        std::printf("    BRASS-only diode-AND (f2=3*f1, DCO2=OFF): rms=%.4f dc=%.2e\n", brsRms, brsDc);
        check(brsRms > 0.05 && brsDc < 5e-3,
              "BRASS 4x-OS wired-AND renders clean level with DCO-2 direct switch OFF and low DC");

        // 4e) C6 (1049.32 Hz) linear sawtooth 4x PolyBLEP4 + SSM2044 HalfbandCascade aliasing cleanliness.
        // Every alias <= 20 kHz is crushed below -80 dBc (+16..20 dB cleaner than 1x PolyBLEP4, with zero
        // sinc^4 passband droop); only h=23 (24.13 kHz -> 23.87 kHz) sits inside the 0.45..0.55*fs halfband
        // transition band (-47.5 dBc, 134 Hz below Nyquist).
        eng.setSampleRate(48000.0);
        VoiceBoardState hwC6 = makeNeutralHw();
        hwC6.dco1Div.fill(953);   // C6 = 1049.32 Hz (4.000 MHz / 4 / 953)
        hwC6.shDac[0] = 672;      // Exact C6 Slope DAC
        hwC6.shDac[0x08] = 550;   // Wide-open cutoff
        hwC6.shDac[0x19] = 3;     // Saw ON
        std::vector<float> bufC6(16384);
        for (int i = 0; i < 16384; ++i) { float l = 0, r = 0; eng.processSample(hwC6, l, r); bufC6[i] = l; }
        auto bhMag = [&](double f) {
            double re = 0, im = 0, ws = 0, w = 2.0 * kPi * f / 48000.0;
            for (int i = 0; i < 8192; ++i) {
                double t = 2.0 * kPi * i / 8191.0;
                double win = 0.35875 - 0.48829 * std::cos(t) + 0.14128 * std::cos(2.0 * t) - 0.01168 * std::cos(3.0 * t);
                double v = double(bufC6[6000 + i]) * win;
                re += v * std::cos(w * i); im -= v * std::sin(w * i); ws += win;
            }
            return 2.0 * std::hypot(re, im) / ws;
        };
        const double c6Fund = std::max(1e-9, bhMag(1049.318));
        double c6WorstAll = 0.0, c6Worst20k = 0.0, c6Worst17k = 0.0;
        for (int h = 23; h <= 55; ++h) {
            double al = std::fmod(h * 1049.318, 48000.0);
            if (al > 24000.0) al = 48000.0 - al;
            double rem = std::fmod(al, 1049.318);
            if (rem < 40.0 || 1049.318 - rem < 40.0) continue;
            const double mag = bhMag(al);
            c6WorstAll = std::max(c6WorstAll, mag);
            if (al <= 20000.0) c6Worst20k = std::max(c6Worst20k, mag);
            if (al <= 17000.0) c6Worst17k = std::max(c6Worst17k, mag);
        }
        auto toDbc = [c6Fund](double mag) { return 20.0 * std::log10(std::max(1e-12, mag / c6Fund)); };
        const double c6AliasAll = toDbc(c6WorstAll);
        const double c6Alias20k = toDbc(c6Worst20k);
        const double c6Alias17k = toDbc(c6Worst17k);
        std::printf("    DCO-1 Linear Saw C6 (1049.32 Hz) worst folded alias: all=%.1f dBc, <=20kHz=%.1f dBc, <=17kHz=%.1f dBc\n",
                    c6AliasAll, c6Alias20k, c6Alias17k);
        check(c6Alias17k < -80.0 && c6Alias20k < -80.0 && c6AliasAll < -46.0,
              "DCO-1 4x PolyBLEP4 + halfband keeps C6 aliases below -80 (<=20k) and -46 dBc (Nyquist transition)");

        // 4f) Avalanche Noise RMS invariance between 44.1 kHz and 96 kHz
        double nRms44 = 0.0, nRms96 = 0.0;
        for (double sr : { 44100.0, 96000.0 }) {
            eng.setSampleRate(sr);
            VoiceBoardState hwn = makeNeutralHw();
            hwn.shDac[0x29] = 3; // Noise = 99
            double ns = 0.0;
            int NN = int(sr * 0.5);
            for (int i = 0; i < NN; ++i) {
                float l = 0, r = 0;
                eng.processSample(hwn, l, r);
                if (i >= int(sr * 0.05)) ns += l * l;
            }
            double rms = std::sqrt(ns / (sr * 0.45));
            if (sr < 50000.0) nRms44 = rms; else nRms96 = rms;
        }
        double noiseDiffDb = std::abs(20.0 * std::log10(nRms96 / std::max(1e-9, nRms44)));
        std::printf("    Avalanche Noise RMS: 44.1k=%.4f vs 96k=%.4f (diff=%.2f dB)\n", nRms44, nRms96, noiseDiffDb);
        check(noiseDiffDb < 0.8, "Avalanche noise generator maintains constant RMS across 44.1 kHz .. 96 kHz (< 0.8 dB)");
    }

    // -------------------------------------------------------------------------
    // 5. Regression checks: SSM2044 extreme drive, BBD overload, Pit8253 ch=3
    // -------------------------------------------------------------------------
    {
        Ssm2044Filter flt;
        flt.setSampleRate(48000.0);
        bool ssmExtOk = true;
        double maxAbs = 0.0;
        for (int i = 0; i < 4000; ++i) {
            double u = (i & 1) ? 100.0 : -100.0;
            double y = flt.process(u, (i % 200) < 100 ? 6000.0 : 18000.0, 4.85);
            if (!std::isfinite(y) || std::abs(y) > 25.0) ssmExtOk = false;
            maxAbs = std::max(maxAbs, std::abs(y));
        }
        std::printf("    SSM2044 +/-100 extreme alternating drive: maxAbs=%.3f ok=%s\n", maxAbs, ssmExtOk ? "YES" : "NO");
        check(ssmExtOk, "SSM2044 remains finite and bounded under +/-100 overdrive with clamped Pade fastTanh");

        // 120 kHz 1x OS non-convergence regression (iter==3 exact fastTanh state-derivative refresh)
        {
            Ssm2044Filter f120;
            f120.setSampleRate(120000.0);
            bool ok120 = true;
            for (int i = 0; i < 4000; ++i) {
                const double phase = std::fmod(i * (45000.0 / 120000.0), 1.0);
                const double ySaw = f120.process(3.0 * (2.0 * phase - 1.0), 45000.0, 4.85);
                if (!std::isfinite(ySaw) || std::abs(ySaw) > 25.0) ok120 = false;
            }
            f120.reset();
            for (int i = 0; i < 4000; ++i) {
                const double u = (i & 1) ? 100.0 : -100.0;
                const double yStep = f120.process(u, 80000.0, 4.9);
                if (!std::isfinite(yStep) || std::abs(yStep) > 25.0) ok120 = false;
            }
            check(ok120, "SSM2044 120 kHz 1x OS hot 45 kHz saw and +/-100 fc=80 kHz k=4.9 remain bounded");
        }

        BbdEnsemble ens;
        ens.setSampleRate(48000.0);
        bool bbdExtOk = true;
        double bbdMax = 0.0, bbdSettledMax = 0.0;
        for (int i = 0; i < 4000; ++i) {
            double l = 0.0, r = 0.0;
            ens.process(1000.0 * std::sin(0.03 * i), true, l, r);
            if (!std::isfinite(l) || !std::isfinite(r) || std::abs(l) > 1050.0 || std::abs(r) > 1050.0) bbdExtOk = false;
            bbdMax = std::max({ bbdMax, std::abs(l), std::abs(r) });
            if (i >= 3000) bbdSettledMax = std::max({ bbdSettledMax, std::abs(l), std::abs(r) });
        }
        // Pure 100% wet companded path must stay tightly bounded (no cubic sign-inversion blowup)
        if (bbdSettledMax > 20.0) bbdExtOk = false;
        std::printf("    BBD Ensemble +/-1000 input overload: maxAbs=%.3f settledMax=%.3f ok=%s\n",
                    bbdMax, bbdSettledMax, bbdExtOk ? "YES" : "NO");
        check(bbdExtOk, "BBD Ensemble remains finite and bounded (< 20.0) under extreme overload");

        Pit8253 pit;
        pit.reset();
        pit.write(3, 0x34); // ch 0, lobyte/hibyte, mode 2
        pit.write(0, 0x00);
        pit.write(0, 0x00); // reload 0 -> 65536
        check(pit.divisor(0) == 65536 && pit.divisor(3) == 0 && pit.divisor(-1) == 0
                  && &pit.channel(3) == &pit.channel(0) && &pit.channel(-1) == &pit.channel(0),
              "Pit8253 ch=0 0x0000 wraps to 65536 and out-of-range channel access stays in bounds");

        // Control word rw==0 latches without clearing loaded; rw!=0 clears loaded & pendingLsb; odd mode3Duty
        pit.write(3, 0x00); // counter latch (rw == 0)
        const bool latchPreserved = pit.channel(0).loaded && pit.divisor(0) == 65536;
        pit.write(0, 0xAA); // partial LSB
        pit.write(3, 0x36); // rw == 3 != 0, mode 3
        const bool cwCleared = !pit.channel(0).loaded && pit.divisor(0) == 0
                            && pit.channel(0).pendingLsb == 0 && !pit.channel(0).expectMsb;
        const bool dutyOk = Pit8253::mode3Duty(1) == 0.5 && Pit8253::mode3Duty(4) == 0.5
                         && std::abs(Pit8253::mode3Duty(5) - 0.6) < 1e-12
                         && std::abs(Pit8253::mode3Duty(3) - 2.0 / 3.0) < 1e-12;
        check(latchPreserved && cwCleared && dutyOk,
              "Pit8253 CW clears loaded/pendingLsb only for rw != 0 and computes exact odd mode3Duty");
    }

    // -------------------------------------------------------------------------
    // 6. Hardware-Accuracy Regressions: EG, Polarity, VCF, Routing, INH, Slew, Mixer
    // -------------------------------------------------------------------------
    {
        // 6a) EG dual-switch attack (~220.5 ms), VCF EG peak-independent attack, Sustain=99 headroom, retrigger kick
        {
            AnalogEngine eng;
            eng.setSampleRate(48000.0);
            eng.setVintageDrift(0.0f);
            VoiceBoardState hw = makeNeutralHw();
            hw.upperVcaEgDiv = { 480, 480, 480 };
            hw.shDac[0x26] = 1023;
            int atkSamples = -1;
            for (int i = 0; i < 24000; ++i) {
                float l = 0.0f, r = 0.0f;
                eng.processSample(hw, l, r);
                if (eng.voiceEnvLevel(0) >= 0.999f) { atkSamples = i + 1; break; }
            }
            const double atkMs = 1000.0 * double(atkSamples) / 48000.0;
            std::printf("    EG dual-switch attack @ div=480: %.2f ms (expect ~220.5 ms)\n", atkMs);
            check(std::abs(atkMs - 220.5) < 5.0, "EG dual-switch attack (2x CD4066B) hits ~220.5 ms at div=480");

            auto vcfPeakTimeMs = [](uint16_t peakDac) {
                AnalogEngine e;
                e.setSampleRate(48000.0);
                e.setVintageDrift(0.0f);
                VoiceBoardState h = makeNeutralHw();
                h.shDac[0x19] = 3;    // Saw ON
                h.shDac[0x08] = 940;  // 83 cnt (~296 Hz base cutoff; keeps 1 kHz saw above gate transient at peakDac=513)
                h.shDac[0x13] = peakDac;
                h.shDac[0x16] = 1023; // VCF sustain = 0
                h.dco1Div.fill(1000); // 1 kHz
                h.upperVcfEgDiv = { 480, 480, 480 };
                double bestRms = -1.0;
                int bestBlk = 0;
                for (int blk = 0; blk < 220; ++blk) { // 2 ms blocks over 440 ms
                    double s = 0.0;
                    for (int i = 0; i < 96; ++i) {
                        float l = 0.0f, r = 0.0f;
                        e.processSample(h, l, r);
                        s += double(r) * r;
                    }
                    if (blk >= 15 && s > bestRms) { bestRms = s; bestBlk = blk; }
                }
                return double(bestBlk) * 2.0 + 1.0;
            };
            const double tFull = vcfPeakTimeMs(3);
            const double tHalf = vcfPeakTimeMs(513);
            std::printf("    VCF EG peak time: peakDac=3 -> %.1f ms, peakDac=513 -> %.1f ms\n", tFull, tHalf);
            check(std::abs(tFull - 220.5) < 25.0 && std::abs(tHalf - tFull) < 20.0,
                  "VCF EG attack time (~220.5 ms) is independent of peak DAC level");

            eng.reset();
            VoiceBoardState hws = makeNeutralHw();
            hws.shDac[0x26] = 3; // Sustain = 99 (11.00 / 10.89 = 1.0101)
            hws.upperVcaEgDiv = { 6, 20, 480 };
            for (int i = 0; i < 9600; ++i) { float l = 0.0f, r = 0.0f; eng.processSample(hws, l, r); }
            const double sustEnv = eng.voiceEnvLevel(0);
            hws.gateLatch = 0x00;
            { float l = 0.0f, r = 0.0f; eng.processSample(hws, l, r); }
            hws.gateLatch = 0x01;
            double kickPeak = sustEnv;
            for (int i = 0; i < 400; ++i) {
                float l = 0.0f, r = 0.0f;
                eng.processSample(hws, l, r);
                kickPeak = std::max(kickPeak, double(eng.voiceEnvLevel(0)));
            }
            check(sustEnv > 1.005 && sustEnv < 1.02 && (kickPeak - sustEnv) > 0.03,
                  "EG Sustain=99 retains headroom (> 1.005) and gate retrigger produces 1 ms kick");
        }

        // 6b) PW=98 positive dry skew & no bogus 998 comparator cutoff; linear sawtooth falling dry polarity
        {
            AnalogEngine eng;
            eng.setSampleRate(48000.0);
            eng.setVintageDrift(0.0f);
            VoiceBoardState hw = makeNeutralHw();
            hw.shDac[0x20] = 965; // PW = 98 (inv = 58, narrow low -> narrow positive spike after -1 flip)
            std::vector<double> pwBuf(8000);
            for (int i = 0; i < 16000; ++i) {
                float l = 0.0f, r = 0.0f;
                eng.processSample(hw, l, r);
                if (i >= 8000) pwBuf[i - 8000] = double(r);
            }
            const double pwSkew = sampleSkewness(pwBuf);
            hw.shDac[0x20] = 1005; // > 998, must stay audible
            double narL = 0.0, narR = 0.0;
            measureEngineRms(eng, hw, 4000, 4000, narL, narR);
            check(pwSkew > 1.0 && narR > 1e-3,
                  "PW=98 yields narrow positive dry spikes (skew > 1.0) and shDac=1005 stays active");

            eng.reset();
            VoiceBoardState hwSaw = makeNeutralHw();
            hwSaw.shDac[0x19] = 3; // Saw ON
            std::vector<double> dxBuf;
            dxBuf.reserve(10000);
            double prev = 0.0;
            int posCount = 0;
            for (int i = 0; i < 16000; ++i) {
                float l = 0.0f, r = 0.0f;
                eng.processSample(hwSaw, l, r);
                if (i >= 6000) {
                    const double dx = double(r) - prev;
                    dxBuf.push_back(dx);
                    if (dx > 0.0) ++posCount;
                }
                prev = double(r);
            }
            const double fracPos = double(posCount) / double(dxBuf.size());
            const double dxSkew = sampleSkewness(dxBuf);
            check(fracPos < 0.25 && dxSkew > 1.5,
                  "Linear sawtooth outputs falling dry polarity (positive derivative skew)");
        }

        // 6c) BRASS diode-AND ratio vs Saw & clamp-to-silence when DCO-2 is stopped low
        {
            AnalogEngine eng;
            eng.setSampleRate(48000.0);
            eng.setVintageDrift(0.0f);
            VoiceBoardState hwSaw = makeNeutralHw();
            hwSaw.shDac[0x19] = 3;
            double sL = 0.0, sR = 0.0, bL = 0.0, bR = 0.0, mL = 0.0, mR = 0.0;
            measureEngineRms(eng, hwSaw, 12000, 8000, sL, sR);
            eng.reset();
            VoiceBoardState hwBr = makeNeutralHw();
            hwBr.shDac[0x1D] = 3;
            measureEngineRms(eng, hwBr, 12000, 8000, bL, bR);
            eng.reset();
            hwBr.dco2Div.fill(0); // Stopped DCO-2 -> 0 V cathode clamps BRASS node to constant 0.6 V
            measureEngineRms(eng, hwBr, 16000, 8000, mL, mR);
            const double ratio = bR / std::max(1e-9, sR);
            check(ratio > 0.35 && ratio < 0.95 && mR < 5e-4,
                  "BRASS diode-AND matches expected ratio vs Saw and mutes when DCO-2 is held low");

            // Relative group delay between direct Saw (brassOn=false) and Saw+BRASS clamped flat (dco2Div=0)
            // must be ~0 samples across 1-8 kHz @ 48 kHz (aligned on the filter's exact sub-sample grid).
            auto complexFund = [](const std::vector<float>& buf, int start, int N, double hz, double sr) {
                double re = 0.0, im = 0.0;
                const double w = 2.0 * kPi * hz / sr;
                for (int i = 0; i < N; ++i) {
                    const double win = 0.5 * (1.0 - std::cos(2.0 * kPi * i / double(N - 1)));
                    const double v = double(buf[size_t(start + i)]) * win;
                    re += v * std::cos(w * i);
                    im -= v * std::sin(w * i);
                }
                return std::pair<double, double>{ re, im };
            };
            double maxLagSamples = 0.0;
            for (double div : { 1000.0, 500.0, 250.0, 125.0 }) { // 1, 2, 4, 8 kHz @ 4 MHz / 4
                const double fHz = 1000000.0 / div;
                auto renderVoice = [&](bool enableBrassClamp) {
                    AnalogEngine e;
                    e.setSampleRate(48000.0);
                    e.setVintageDrift(0.0f);
                    e.setMasterVolume(0.25f);
                    VoiceBoardState h = makeNeutralHw();
                    h.dco1Div.fill(uint32_t(div));
                    h.dco2Div.fill(0); // Held low -> BRASS adds pure DC clamp, isolating path group delay
                    h.shDac[0] = uint16_t(std::lround(480.0 + 96.0 * std::log2(fHz / 261.625565)));
                    h.shDac[0x19] = 3; // Saw ON
                    h.shDac[0x1D] = enableBrassClamp ? 3 : 1023;
                    std::vector<float> out(4096);
                    for (int i = 0; i < 4096; ++i) { float l = 0.0f, r = 0.0f; e.processSample(h, l, r); out[size_t(i)] = r; }
                    return complexFund(out, 2048, 1024, fHz, 48000.0);
                };
                const auto [ar, ai] = renderVoice(false);
                const auto [br, bi] = renderVoice(true);
                const double dPhi = std::atan2(bi * ar - br * ai, br * ar + bi * ai);
                const double lag = std::abs(dPhi) / (2.0 * kPi * fHz / 48000.0);
                maxLagSamples = std::max(maxLagSamples, lag);
            }
            std::printf("    BRASS vs direct Saw path max group-delay diff (1..8 kHz @ 48 kHz) = %.4f samples\n",
                        maxLagSamples);
            check(maxLagSamples < 0.05,
                  "BRASS and direct Saw paths stay phase-aligned (< 0.05 samples) across 1-8 kHz @ 48 kHz");

            // High-note BRASS-only (f2 = 2*f1) aliasing floor <= 18 kHz via SSM2044 halfband decimator
            auto measureBrassAliasDbc = [](uint32_t dco1Div) {
                AnalogEngine e;
                e.setSampleRate(48000.0);
                e.setVintageDrift(0.0f);
                e.setMasterVolume(0.25f);
                const double f1 = 1000000.0 / double(dco1Div);
                VoiceBoardState h = makeNeutralHw();
                h.dco1Div.fill(dco1Div);
                h.dco2Div.fill(dco1Div / 2);
                h.shDac[0] = uint16_t(std::lround(480.0 + 96.0 * std::log2(f1 / 261.625565)));
                h.shDac[0x08] = 500; // Wide-open cutoff so ultrasonic aliases remain exposed
                h.shDac[0x1D] = 3;   // BRASS ON (direct Saw & DCO-2 OFF)
                std::vector<float> buf(16384);
                for (int i = 0; i < 16384; ++i) { float l = 0.0f, r = 0.0f; e.processSample(h, l, r); buf[size_t(i)] = r; }
                auto bh = [&](double f) {
                    double re = 0.0, im = 0.0, ws = 0.0;
                    const double w = 2.0 * kPi * f / 48000.0;
                    for (int i = 0; i < 8192; ++i) {
                        const double t = 2.0 * kPi * i / 8191.0;
                        const double win = 0.35875 - 0.48829 * std::cos(t) + 0.14128 * std::cos(2.0 * t) - 0.01168 * std::cos(3.0 * t);
                        const double v = double(buf[size_t(6000 + i)]) * win;
                        re += v * std::cos(w * i);
                        im -= v * std::sin(w * i);
                        ws += win;
                    }
                    return 2.0 * std::hypot(re, im) / ws;
                };
                const double fund = std::max(1e-9, bh(f1));
                double worst = 0.0;
                for (int harm = 1; harm <= 120; ++harm) {
                    double al = std::fmod(double(harm) * f1, 48000.0);
                    if (al > 24000.0) al = 48000.0 - al;
                    if (al > 18000.0 || al < 40.0) continue;
                    const double rem = std::fmod(al, f1);
                    if (rem < 40.0 || f1 - rem < 40.0) continue;
                    worst = std::max(worst, bh(al));
                }
                return 20.0 * std::log10(std::max(1e-12, worst / fund));
            };
            const double brsC6Alias = measureBrassAliasDbc(953); // C6 ~1049.3 Hz
            const double brsC7Alias = measureBrassAliasDbc(478); // C7 ~2092.1 Hz
            std::printf("    BRASS-only (f2=2*f1) worst alias <=18 kHz: C6=%.1f dBc, C7=%.1f dBc\n",
                        brsC6Alias, brsC7Alias);
            check(brsC6Alias < -55.0 && brsC7Alias < -35.0,
                  "BRASS halfband decimation suppresses <=18 kHz aliases on C6 (<-55 dBc) and C7 (<-35 dBc)");
        }

        // 6d) VCF Cutoff=50 anchor (932.33 Hz), 25.4 cnt/oct tracking, linear Res taper, & I2 7.23 kHz LPF
        {
            auto measureOscHz = [](uint16_t cutDac) {
                AnalogEngine e;
                e.setSampleRate(48000.0);
                e.setVintageDrift(0.0f);
                VoiceBoardState h = makeNeutralHw();
                h.shDac[0x08] = cutDac;
                h.shDac[0x10] = 513; // Exact 2.250 V VCF LFO center
                h.shDac[0x23] = 3;   // Res = 99 self-oscillation
                std::vector<float> b(32000);
                for (int i = 0; i < 32000; ++i) {
                    float l = 0.0f, r = 0.0f;
                    e.processSample(h, l, r);
                    b[i] = r;
                }
                double fm = 0.0, am = 0.0;
                const double expect = 30.7707 * std::pow(2.0, double(1023 - cutDac) / 25.4);
                findPeakFreq(b, 20000, 8192, expect * 0.85, expect * 1.15, 48000.0, fm, am);
                return fm;
            };
            const double f50 = measureOscHz(898); // 125 cnt -> 932.33 Hz
            const double fHi = measureOscHz(847); // 176 cnt -> +51 cnt
            const double slopeErrCt = std::abs(1200.0 * std::log2(fHi / (f50 * std::pow(2.0, 51.0 / 25.4))));
            std::printf("    VCF anchor: Cutoff=50 (dac=898) -> %.2f Hz, +51 cnt -> %.2f Hz (err=%.1f ct)\n",
                        f50, fHi, slopeErrCt);
            check(std::abs(f50 - 932.33) < 10.0 && slopeErrCt < 15.0,
                  "VCF Cutoff=50 anchors at 932.33 Hz and tracks 25.4 cnt/oct");

            auto resPassbandDb = [](uint16_t resDac) {
                AnalogEngine e;
                e.setSampleRate(48000.0);
                e.setVintageDrift(0.0f);
                VoiceBoardState h = makeNeutralHw();
                h.shDac[0x1B] = 1023; // Sub ON (low odd harmonics avoid Q-cell compression at fc)
                h.shDac[0x08] = 855;  // 168 cnt (~3014 Hz)
                h.shDac[0x10] = 513;
                h.shDac[0x23] = resDac;
                h.dco1Div.fill(2500); // 400 Hz -> Sub = 200 Hz (deep in passband)
                std::vector<float> b(16384);
                for (int i = 0; i < 16384; ++i) { float l = 0.0f, r = 0.0f; e.processSample(h, l, r); b[i] = r; }
                return 20.0 * std::log10(std::max(1e-9, dftMag(b, 6000, 8192, 200.0, 48000.0)));
            };
            const double dbR0 = resPassbandDb(975);
            const double dbRMid = resPassbandDb(817) - dbR0;
            const double dbR98 = resPassbandDb(659) - dbR0;
            check(dbRMid > -10.5 && dbRMid < -8.3 && dbR98 > -15.0 && dbR98 < -12.0,
                  "SSM2044 resonance uses linear taper (k=1.96 mid -> -9.4 dB, k=3.92 -> -13.8 dB)");

            AnalogEngine engLp;
            engLp.setSampleRate(48000.0);
            engLp.setVintageDrift(0.0f);
            engLp.setMasterVolume(0.25f);
            VoiceBoardState hwLp = makeNeutralHw();
            hwLp.shDac[0x08] = 823; // 200 cnt -> ~7222 Hz (I2 corner = 7234.3 Hz)
            hwLp.shDac[0x10] = 513;
            hwLp.shDac[0x23] = 3;
            double sOut = 0.0, sDir = 0.0;
            for (int i = 0; i < 32000; ++i) {
                float l = 0.0f, r = 0.0f, u = 0.0f, lo = 0.0f;
                engLp.processSampleMulti(hwLp, l, r, &u, &lo);
                if (i >= 22000) { sOut += double(r) * r; sDir += double(u) * u; }
            }
            const double i2Db = 10.0 * std::log10(std::max(1e-18, sOut) / std::max(1e-18, sDir));
            std::printf("    I2 7.23 kHz LPF (outR / upperOut @ 7.22 kHz) = %.2f dB\n", i2Db);
            check(i2Db > -3.9 && i2Db < -2.5, "I2 7.23 kHz matched-Z main LPF hits ~-3 dB corner");
        }

        // 6e) Single R/L +0.75 dB, Split hard L/R & +5.85 dB jump, SWAP ON post-VCA only, LOWER pot curve
        {
            AnalogEngine eng;
            const bool defLower = eng.lowerVolume() == 0.35f;
            eng.setSampleRate(48000.0);
            eng.setVintageDrift(0.0f);
            eng.setMasterVolume(0.25f); // Stay in linear region of njm4558Rail
            VoiceBoardState hw = makeNeutralHw();
            hw.shDac[0x19] = 3; // Upper Saw ON
            double sL = 0.0, sR = 0.0;
            measureEngineRms(eng, hw, 6000, 6000, sL, sR);
            const double singleRlDb = 20.0 * std::log10(sR / std::max(1e-12, sL));

            // Split 2-6: voice 0 -> hard R (+5.85 dB jump vs Single R)
            eng.reset();
            hw.shDac[0x1F] = 3;    // Split active
            hw.shDac[0x2F] = 1023; // SWAP OFF
            double uL = 0.0, uR = 0.0;
            measureEngineRms(eng, hw, 6000, 6000, uL, uR);
            const double splitJumpDb = 20.0 * std::log10(uR / std::max(1e-12, sR));
            const uint8_t mask26 = eng.lowerVoiceMask();

            // Split 2-6: voice 6 -> hard L, verify LOWER pot at 0.0 (never -inf), 0.35 (unity), 1.0
            eng.reset();
            hw.gateLatch = 0x40;
            hw.shDac[0x19] = 1023;
            hw.shDac[0x1A] = 3; // Lower Saw ON
            auto measLower = [&](float pot) {
                eng.setLowerVolume(pot);
                double l = 0.0, r = 0.0;
                measureEngineRms(eng, hw, 6000, 6000, l, r);
                return std::pair<double, double>{ l, r };
            };
            const auto [l0, r0] = measLower(0.0f);
            const auto [l35, r35] = measLower(0.35f);
            const auto [l10, r10] = measLower(1.0f);
            const double db0 = 20.0 * std::log10(std::max(1e-12, l0) / uR);
            const double db35 = 20.0 * std::log10(std::max(1e-12, l35) / uR);
            const double db10 = 20.0 * std::log10(std::max(1e-12, l10) / uR);

            // SWAP ON (Split 6-2): voice 0 reads pre-swap upperSawOn (0x19), routes post-VCA to hard L
            eng.setLowerVolume(0.35f);
            eng.reset();
            VoiceBoardState hwSw = makeNeutralHw();
            hwSw.shDac[0x1F] = 3;
            hwSw.shDac[0x2F] = 3;    // SWAP ON
            hwSw.shDac[0x19] = 3;    // Physical A-side Saw ON
            hwSw.shDac[0x1A] = 1023; // Physical C-side Saw OFF
            hwSw.gateLatch = 0x01;
            double swL = 0.0, swR = 0.0, swOffL = 0.0, swOffR = 0.0;
            measureEngineRms(eng, hwSw, 6000, 6000, swL, swR);
            const uint8_t mask62 = eng.lowerVoiceMask();
            eng.reset();
            hwSw.shDac[0x19] = 1023;
            hwSw.shDac[0x1A] = 3;
            measureEngineRms(eng, hwSw, 6000, 6000, swOffL, swOffR);

            check(defLower && std::abs(singleRlDb - 0.75) < 0.10 && uL < 1e-6 && mask26 == 0xC0
                      && std::abs(splitJumpDb - 5.85) < 0.15 && r0 < 1e-6 && r35 < 1e-6 && r10 < 1e-6
                      && l0 > 0.005 && std::abs(db0 - (-12.79)) < 0.4 && std::abs(db35 - (-0.12)) < 0.4
                      && std::abs(db10 - 8.26) < 0.6,
                  "ST-17 Single R/L (+0.75 dB), Split hard L/R (+5.85 dB), & LOWER pot (0/0.35/1.0) match");
            check(mask62 == 0x3F && swL > 0.01 && swR < 1e-6 && swOffL < 1e-4 && swOffR < 1e-4,
                  "SWAP ON (Split 6-2) applies post-VCA only while keeping pre-swap sawOn lookup");
        }

        // 6f) INH mute strobe attenuation & ~62.5 ms recovery
        {
            AnalogEngine eng;
            eng.setSampleRate(48000.0);
            VoiceBoardState hw = makeNeutralHw();
            hw.shDac[0x19] = 3;
            double bL = 0.0, bR = 0.0, mL = 0.0, mR = 0.0, aL = 0.0, aR = 0.0, sL = 0.0, sR = 0.0;
            measureEngineRms(eng, hw, 4000, 2000, bL, bR);
            hw.inhStrobeCount = 1; // Falling edge strobe on latch2030.0
            measureEngineRms(eng, hw, 1200, 1200, mL, mR); // 25..50 ms (muted)
            measureEngineRms(eng, hw, 2400, 2000, aL, aR); // 100..142 ms (recovered)
            measureEngineRms(eng, hw, 1000, 1000, sL, sR); // Steady count does not re-trigger
            const double muteDb = 20.0 * std::log10(std::max(1e-12, mR) / std::max(1e-12, bR));
            const double recDb = std::abs(20.0 * std::log10(std::max(1e-12, aR) / std::max(1e-12, bR)));
            const double holdDb = std::abs(20.0 * std::log10(std::max(1e-12, sR) / std::max(1e-12, bR)));
            check(muteDb < -30.0 && recDb < 0.5 && holdDb < 0.5,
                  "INH mute strobe attenuates > 30 dB and recovers cleanly after ~62.5 ms");
        }

        // 6g) TL082S feedback-loop asymmetric slew (grp 0 ~2.2:1 vs grp 1 ~1.7:1, 10%-90%)
        {
            auto measureSlewRatio = [](int voiceIdx, int grp) {
                AnalogEngine e;
                e.setSampleRate(48000.0);
                e.setVintageDrift(0.0f);
                e.setMasterVolume(0.25f);
                VoiceBoardState h = makeNeutralHw();
                h.gateLatch = uint8_t(1u << voiceIdx);
                h.shDac[0x19] = 3;
                h.shDac[0x08 + voiceIdx] = 870; // 153 cnt (~2 kHz center)
                h.dco1Div.fill(500);            // 2 kHz (exact 2 cycles per 48-sample / 1 ms block)
                auto steadyRms = [&](uint16_t lfoDac) {
                    h.shDac[0x10 + grp] = lfoDac;
                    double l = 0.0, r = 0.0;
                    measureEngineRms(e, h, 16800, 960, l, r);
                    return r;
                };
                const double rms10 = steadyRms(921); // 0.45 V
                const double rms90 = steadyRms(105); // 4.05 V
                auto stepTimeMs = [&](uint16_t startDac, uint16_t endDac, bool rising) {
                    (void)steadyRms(startDac);
                    h.shDac[0x10 + grp] = endDac;
                    int tA = -1, tB = -1;
                    for (int ms = 0; ms < 350; ++ms) {
                        double s = 0.0;
                        for (int i = 0; i < 48; ++i) {
                            float l = 0.0f, r = 0.0f;
                            e.processSample(h, l, r);
                            s += double(r) * r;
                        }
                        const double rms = std::sqrt(s / 48.0);
                        if (rising) {
                            if (tA < 0 && rms >= rms10) tA = ms;
                            if (tA >= 0 && tB < 0 && rms >= rms90) { tB = ms; break; }
                            continue;
                        }
                        if (tA < 0 && rms <= rms90) tA = ms;
                        if (tA >= 0 && tB < 0 && rms <= rms10) { tB = ms; break; }
                    }
                    return (tA >= 0 && tB > tA) ? double(tB - tA) : -1.0;
                };
                const double tUp = stepTimeMs(1023, 3, true);
                const double tDn = stepTimeMs(3, 1023, false);
                return (tUp > 0.0 && tDn > 0.0) ? (tUp / tDn) : -1.0;
            };
            const double r0 = measureSlewRatio(0, 0);
            const double r1 = measureSlewRatio(4, 1);
            std::printf("    TL082S VCF-LFO slew ratio (up/dn): grp0=%.2f, grp1=%.2f\n", r0, r1);
            check(r0 > 1.8 && r0 < 2.6 && r1 > 1.4 && r1 < 2.1 && (r0 - r1) > 0.25,
                  "TL082S feedback-loop slew is asymmetric and heavier-loaded on group 0 than group 1");
        }

        // 6h) Passive mixer loading shift (~+3.96 dB on Sub when Saw + DCO-2 switched off)
        {
            auto subMagDb = [](bool loadOn) {
                AnalogEngine e;
                e.setSampleRate(48000.0);
                e.setVintageDrift(0.0f);
                e.setMasterVolume(0.25f);
                VoiceBoardState h = makeNeutralHw();
                h.dco1Div.fill(1000); // 1 kHz -> Sub = 500 Hz
                h.dco2Div.fill(1000);
                h.shDac[0x1B] = 1023; // Sub ON
                h.shDac[0x19] = loadOn ? 3 : 1023;
                h.latch2038 = loadOn ? 0x01 : 0x00;
                std::vector<float> b(16384);
                for (int i = 0; i < 16384; ++i) { float l = 0.0f, r = 0.0f; e.processSample(h, l, r); b[i] = r; }
                return 20.0 * std::log10(std::max(1e-9, dftMag(b, 6000, 8192, 500.0, 48000.0)));
            };
            const double shiftDb = subMagDb(false) - subMagDb(true);
            std::printf("    Passive mixer loading shift (Sub, Saw+DCO2 off vs on): %+.2f dB\n", shiftDb);
            check(shiftDb > 3.4 && shiftDb < 4.3, "Passive mixer loading shifts Sub level by ~+3.5..+4.0 dB");
        }

        // 6i) 2SA798 emitter cutoff, BA6110 bus HPF 0 Hz bypass/smoothing, setVintageDrift(0), & deferred reload
        {
            AnalogEngine eng;
            eng.setSampleRate(48000.0);
            eng.setVintageDrift(0.0f);
            VoiceBoardState hw = makeNeutralHw();
            hw.shDac[0x19] = 3;
            hw.upperVcaEgDiv = { 6, 15, 480 };
            hw.shDac[0x26] = 1003; // vcaEnv ~ 0.0198 < 0.027 emitter cutoff
            double cutL = 0.0, cutR = 0.0, onL = 0.0, onR = 0.0;
            measureEngineRms(eng, hw, 7200, 2000, cutL, cutR);
            const double cutEnv = eng.voiceEnvLevel(0);
            hw.shDac[0x26] = 923; // vcaEnv ~ 0.099
            measureEngineRms(eng, hw, 7200, 2000, onL, onR);
            check(cutEnv > 0.015 && cutR < 1e-4 && onR > 5e-3,
                  "2SA798 VCA mutes below 2.7% emitter cutoff and opens cleanly above it");

            // Smooth 10 ms RMS release tail across 2SA798 2.7% Vbe knee (no abrupt cliff at vcaEnv=0.027)
            {
                AnalogEngine relEng;
                relEng.setSampleRate(48000.0);
                relEng.setVintageDrift(0.0f);
                VoiceBoardState relHw = makeNeutralHw();
                relHw.shDac[0x19] = 3;
                relHw.gateLatch = 0x01;
                relHw.shDac[0x26] = 0;
                relHw.upperVcaEgDiv = { 6, 15, 180 };
                int s = 0;
                while (s < 7200) {
                    float l = 0.0f, r = 0.0f;
                    relEng.processSample(relHw, l, r);
                    ++s;
                }
                relHw.gateLatch = 0x00;
                double firstRms = 0.0, lastRms = 0.0, prevRms = -1.0, maxDropDb = 0.0;
                int quietWins = 0;
                bool cliff = false;
                int w = 0;
                while (w < 80) {
                    double sq = 0.0;
                    int k = 0;
                    while (k < 480) {
                        float l = 0.0f, r = 0.0f;
                        relEng.processSample(relHw, l, r);
                        sq += 0.5 * (double(l) * l + double(r) * r);
                        ++k;
                    }
                    const double wrms = std::sqrt(sq / 480.0);
                    if (w == 0) firstRms = wrms;
                    lastRms = wrms;
                    if (wrms > 1.5e-6 && wrms < 5.0e-4) ++quietWins;
                    if (prevRms > 0.0126 && wrms < 1.5e-5) cliff = true;
                    if (prevRms > 0.0 && wrms > 1.5e-5)
                        maxDropDb = std::max(maxDropDb, 20.0 * std::log10(prevRms / wrms));
                    prevRms = wrms;
                    ++w;
                }
                std::printf("  2SA798 release tail: first=%.4f last=%.7f maxDrop=%.2f dB quietWins=%d\n",
                            firstRms, lastRms, maxDropDb, quietWins);
                check(firstRms > 0.03 && !cliff && maxDropDb < 12.0 && quietWins >= 2 && lastRms < 1.0e-6,
                      "2SA798 VCA release fades smoothly through <-66 dB tail without 2.7% cutoff cliff");
            }

            auto hpfFundDb = [](uint16_t hpfDac) {
                AnalogEngine e;
                e.setSampleRate(48000.0);
                e.setVintageDrift(0.0f);
                VoiceBoardState h = makeNeutralHw();
                h.shDac[0x19] = 3;
                h.dco1Div.fill(5000); // 200 Hz
                h.shDac[0x2B] = hpfDac;
                std::vector<float> b(16384);
                for (int i = 0; i < 16384; ++i) { float l = 0.0f, r = 0.0f; e.processSample(h, l, r); b[i] = r; }
                return 20.0 * std::log10(std::max(1e-9, dftMag(b, 6000, 8192, 200.0, 48000.0)));
            };
            check((hpfFundDb(1023) - hpfFundDb(511)) > 14.0,
                  "BA6110 bus HPF bypasses at shDac=1023 and attenuates 200 Hz fundamental at shDac=511");

            auto envDiffAtDrift = [](float drift) {
                AnalogEngine e;
                e.setSampleRate(48000.0);
                e.setVintageDrift(drift);
                VoiceBoardState h = makeNeutralHw();
                h.gateLatch = 0x03;
                h.shDac[0x26] = 1023;
                h.upperVcaEgDiv = { 6, 480, 480 };
                for (int i = 0; i < 8000; ++i) { float l = 0.0f, r = 0.0f; e.processSample(h, l, r); }
                return std::abs(double(e.voiceEnvLevel(0)) - double(e.voiceEnvLevel(1)));
            };
            check(envDiffAtDrift(0.0f) < 1e-6 && envDiffAtDrift(0.15f) > 1e-3,
                  "setVintageDrift(0.0f) matches voices identically while 0.15f preserves spread");

            // Pit8253 deferred DCO-1 reload waits until current phase wraps (no mid-cycle pitch jump)
            eng.reset();
            VoiceBoardState hwDef = makeNeutralHw();
            hwDef.shDac[0x19] = 3;
            hwDef.dco1Div.fill(40000); // 25 Hz (40 ms period; at i=400 phase ~ 0.278)
            for (int i = 0; i < 400; ++i) { float l = 0.0f, r = 0.0f; eng.processSample(hwDef, l, r); }
            hwDef.dco1Div.fill(500); // 2 kHz request; must wait ~29 ms for wrap
            std::vector<float> bDef(2400);
            for (int i = 0; i < 2400; ++i) { float l = 0.0f, r = 0.0f; eng.processSample(hwDef, l, r); bDef[i] = r; }
            const double magBefore = dftMag(bDef, 96, 384, 2000.0, 48000.0);
            const double magAfter = dftMag(bDef, 1700, 480, 2000.0, 48000.0);
            check(magAfter > 0.01 && magAfter > magBefore * 10.0,
                  "DCO-1 defers new 8253 divisor until terminal-count phase wrap");
        }
    }

    std::printf("=== Analog Circuit Verification finished: %d failures ===\n", gFails);
    return gFails;
}
