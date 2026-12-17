#include "dsp/AnalogEngine.h"
#include "dsp/BbdEnsemble.h"
#include "dsp/Ssm2044Filter.h"
#include "emu/Pit8253.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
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
    hw.dco1Div.fill(2268); // A4 = 440.07 Hz in 8'
    hw.dco2Div.fill(2268);
    hw.upperVcfEgDiv = { 6, 480, 480 };
    hw.lowerVcfEgDiv = { 6, 480, 480 };
    hw.upperVcaEgDiv = { 6, 480, 480 };
    hw.lowerVcaEgDiv = { 6, 480, 480 };
    hw.shDac.fill(1023);
    for (int v = 0; v < 8; ++v) {
        hw.shDac[v] = 552;       // Exact A4 Slope DAC (480 + 72)
        hw.shDac[0x08 + v] = 650; // Open VCF cutoff (~16 kHz)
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

int main() {
    std::printf("=== Kawai SX-240 Circuit-Level Analog DSP Verification ===\n");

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
        check((db100_0 - db100_hi) > 7.0 && db1000_hi > 9.0,
              "SSM2044 exhibits authentic passband bass attenuation & strong resonant peak at high Q");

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

        // Verify 100% clickless cutoff sweep right across the 7000 Hz 2x <-> 4x oversampling crossover!
        Ssm2044Filter fSw;
        fSw.setSampleRate(sr);
        double maxJump = 0.0, prevY = 0.0;
        for (int i = 0; i < 4800; ++i) {
            double fc = 5000.0 + 4000.0 * (double(i) / 4800.0); // Smooth sweep 5 kHz -> 9 kHz across 7 kHz!
            double s = 0.4 * std::sin(2.0 * kPi * 440.0 * i / sr);
            double y = fSw.process(s, fc, 3.2);
            if (i > 100) maxJump = std::max(maxJump, std::abs(y - prevY));
            prevY = y;
        }
        std::printf("    SSM2044 5kHz->9kHz sweep (k=3.2) max sample-to-sample delta = %.4f\n", maxJump);
        check(maxJump < 0.05, "SSM2044 derivative-state TPT is 100% clickless across 7 kHz 2x <-> 4x boundary");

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
            for (int i = 0; i < 6000; ++i) fT.decayIdle();
            maxWakeDc = std::max(maxWakeDc, std::abs(fT.process(0.0, 1000.0, 3.5)));
        }
        std::printf("    SSM2044 wake-from-idle DC step = %.2e, 44.1..192kHz overdrive/FM stable = %s\n",
                    maxWakeDc, stabOk ? "YES" : "NO");
        check(maxWakeDc < 1e-12 && stabOk,
              "SSM2044 quiescent-zeroed diff-pair has zero wake DC step & stays stable under extreme overdrive/FM");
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
    }

    // -------------------------------------------------------------------------
    // 3. ST-17 Triple-Phase 3x MN3009 BBD + Signetics NE571 Compander Ensemble
    // -------------------------------------------------------------------------
    {
        BbdEnsemble ens;
        ens.setSampleRate(48000.0);

        // Unity gain across 24 dB dynamic range & stereo balance (measured over 2 full 0.66 Hz LFO cycles = 3.03 s)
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
        check(balOk && corrOk, "ST-17 stereo matrix (L=A+B, R=B+C) maintains < 0.35 dB L/R balance & wide stereo decorrelation");

        // 8.5 kHz Sallen-Key anti-aliasing rolloff & clock aliasing cleanliness
        ens.reset();
        std::vector<float> b3k(48000);
        double s8k = 0.0;
        for (int i = 0; i < 48000; ++i) {
            double s = 0.20 * std::sin(2.0 * kPi * 3000.0 * i / 48000.0);
            double l = 0, r = 0;
            ens.process(s, true, l, r);
            b3k[i] = float(l);
        }
        double main3k = dftMag(b3k, 16384, 16384, 3000.0, 48000.0);
        // Probe worst out-of-band clock-alias frequency away from 3 kHz +/- 350 Hz & harmonics
        double worstSpur = 0.0;
        for (double f = 500.0; f < 18000.0; f += 173.0) {
            if (std::abs(f - 3000.0) < 400.0 || std::abs(f - 6000.0) < 400.0 || std::abs(f - 9000.0) < 400.0) continue;
            worstSpur = std::max(worstSpur, dftMag(b3k, 16384, 16384, f, 48000.0));
        }
        double spurDbc = 20.0 * std::log10(std::max(1e-12, worstSpur) / std::max(1e-9, main3k));
        ens.reset();
        for (int i = 0; i < 32000; ++i) {
            double s = 0.20 * std::sin(2.0 * kPi * 8500.0 * i / 48000.0);
            double l = 0, r = 0;
            ens.process(s, true, l, r);
            if (i >= 12000) s8k += l * l;
        }
        double db8k = 10.0 * std::log10((s8k / 20000.0) / (0.20 * 0.20 * 0.5));
        std::printf("    ST-17 BBD: 3kHz clock-alias spur = %.1f dBc, 8.5kHz Sallen-Key = %.1f dB\n", spurDbc, db8k);
        check(spurDbc < -60.0, "ST-17 2x boxcar-integrated MN3009 crushes clock aliasing spurs below -60 dBc");
        check(db8k < -6.0, "ST-17 3-pole Butterworth Sallen-Key rolls off 8.5 kHz band smoothly (< -6 dB)");

        // Idle silence
        ens.reset();
        double idlePk = 0.0;
        for (int i = 0; i < 24000; ++i) {
            double l = 0, r = 0;
            ens.process(0.0, true, l, r);
            idlePk = std::max({ idlePk, std::abs(l), std::abs(r) });
        }
        check(idlePk < 1e-6, "ST-17 BBD Ensemble produces zero idle noise or DC drift (< -120 dBFS)");

        // Stale-bucket flush check: feed loud audio -> bypass until settled -> re-engage on silence -> must stay silent!
        ens.reset();
        for (int i = 0; i < 4000; ++i) { double l = 0, r = 0; ens.process(0.8 * std::sin(0.1 * i), true, l, r); }
        for (int i = 0; i < 6000; ++i) { double l = 0, r = 0; ens.process(0.0, false, l, r); }
        double stalePk = 0.0;
        for (int i = 0; i < 4000; ++i) {
            double l = 0, r = 0;
            ens.process(0.0, true, l, r);
            stalePk = std::max({ stalePk, std::abs(l), std::abs(r) });
        }
        check(stalePk < 1e-6, "ST-17 BBD flushes stale delay buckets on bypass so re-engaging mid-song never pops");
    }

    // -------------------------------------------------------------------------
    // 4. Full AnalogEngine: Comparator PW=0/OFF, Switched-Resistor EG, BRASS, Noise
    // -------------------------------------------------------------------------
    {
        AnalogEngine eng;
        eng.setSampleRate(48000.0);

        // 4a) PW=0 (shDac[0x20] = 613) -> pure hollow 50% square (H2 < -60 dBc, H3 ~ -9.5 dBc)
        VoiceBoardState hw = makeNeutralHw();
        hw.shDac[0x20] = 613; // PW = 0 exact midpoint
        std::vector<float> buf(16384);
        for (int i = 0; i < 16384; ++i) { float l = 0, r = 0; eng.processSample(hw, l, r); buf[i] = l; }
        double h1 = dftMag(buf, 6000, 8192, 440.07, 48000.0);
        double h2 = dftMag(buf, 6000, 8192, 880.14, 48000.0);
        double h3 = dftMag(buf, 6000, 8192, 1320.21, 48000.0);
        double h2db = 20.0 * std::log10(std::max(1e-9, h2 / std::max(1e-9, h1)));
        double h3db = 20.0 * std::log10(std::max(1e-9, h3 / std::max(1e-9, h1)));
        std::printf("    DCO-1 Comparator PW=0 (shDac=613): H2=%.1f dBc, H3=%.1f dBc\n", h2db, h3db);
        check(h2db < -60.0 && std::abs(h3db - (-9.54)) < 1.2,
              "DCO-1 analog comparator at PW=0 (shDac=613) yields exact 50% hollow square (H2 < -60 dBc)");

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

        // 4c) Switched-Resistor EG (R1=3.3k, C1=100nF): exact 158.4 ms decay at div=480 across 44.1k & 96k,
        //     and >10s hold at div=65536 (param=99)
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
            if (std::abs(decMs - 158.4) > 8.0) egSrOk = false;
        }
        check(egSrOk, "Switched-Resistor EG (3.3k/100nF) hits 158.4 ms tau at div=480 across 44.1 kHz & 96 kHz");

        eng.setSampleRate(48000.0);
        VoiceBoardState hwLong = makeNeutralHw();
        hwLong.shDac[0x26] = 1023;
        hwLong.upperVcaEgDiv = { 6, 65536, 65536 }; // param=99 (8253 0x0000 wrap!)
        for (int i = 0; i < 48000 * 5; ++i) { float l = 0, r = 0; eng.processSample(hwLong, l, r); }
        double envAfter5s = eng.voiceEnvLevel(0);
        std::printf("    Switched-Resistor EG param=99 (div=65536): env after 5.0s = %.3f (expect ~0.79)\n", envAfter5s);
        check(envAfter5s > 0.70 && envAfter5s < 0.88,
              "Switched-Resistor EG honors 8253 65536 wrap at param=99 (~21.6 s glacial hold)");

        // 4d) BRASS 2x anti-aliased ring modulator active with DCO-2 direct switch OFF
        eng.reset();
        VoiceBoardState hwBrs = makeNeutralHw();
        hwBrs.shDac[0x1D] = 3;    // BRASS ON
        hwBrs.latch2038 = 0x00;   // DCO-2 direct OFF
        hwBrs.dco2Div.fill(756);  // 3x frequency (VIBES/CHIME +19 semi!)
        double sumSq = 0.0, sumDc = 0.0;
        for (int i = 0; i < 16384; ++i) {
            float l = 0, r = 0;
            eng.processSample(hwBrs, l, r);
            if (i >= 4096) { sumSq += l * l; sumDc += l; }
        }
        double brsRms = std::sqrt(sumSq / 12288.0);
        double brsDc  = std::abs(sumDc / 12288.0);
        std::printf("    BRASS-only ring mod (f2=3*f1, DCO2=OFF): rms=%.4f dc=%.2e\n", brsRms, brsDc);
        check(brsRms > 0.05 && brsDc < 5e-3,
              "BRASS 2x ring modulator renders clean sidebands with DCO-2 direct switch OFF and low DC");

        // 4e) C6 (1047 Hz) bowed sawtooth 4th-order PolyBLEP4 + PolyBLAMP2 aliasing cleanliness (< -68 dBc)
        eng.setSampleRate(48000.0);
        VoiceBoardState hwC6 = makeNeutralHw();
        hwC6.dco1Div.fill(953);   // C6 = 1047.31 Hz
        hwC6.shDac[0] = 672;      // Exact C6 Slope DAC
        hwC6.shDac[0x08] = 550;   // Wide open cutoff (> 18 kHz)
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
        double c6Fund = bhMag(1047.308);
        double c6WorstAlias = 0.0;
        for (int h = 23; h <= 55; ++h) {
            double al = std::fmod(h * 1047.308, 48000.0);
            if (al > 24000.0) al = 48000.0 - al;
            double rem = std::fmod(al, 1047.308);
            if (rem < 40.0 || 1047.308 - rem < 40.0) continue;
            c6WorstAlias = std::max(c6WorstAlias, bhMag(al));
        }
        double c6AliasDbc = 20.0 * std::log10(std::max(1e-12, c6WorstAlias / std::max(1e-9, c6Fund)));
        std::printf("    DCO-1 Bowed Saw C6 (1047 Hz) worst folded alias = %.1f dBc\n", c6AliasDbc);
        check(c6AliasDbc < -68.0, "DCO-1 PolyBLEP4 + PolyBLAMP2 crushes C6 sawtooth aliasing below -68 dBc");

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
        // Once wetMix settles to 1.0 (dryGain=0.28), wet path must stay bounded (no cubic sign-inversion blowup)
        if (bbdSettledMax > 350.0) bbdExtOk = false;
        std::printf("    BBD Ensemble +/-1000 input overload: maxAbs=%.3f settledMax=%.3f ok=%s\n",
                    bbdMax, bbdSettledMax, bbdExtOk ? "YES" : "NO");
        check(bbdExtOk, "BBD Ensemble remains finite and bounded under extreme overload");

        Pit8253 pit;
        pit.reset();
        pit.write(3, 0x34); // ch 0, lobyte/hibyte, mode 2
        pit.write(0, 0x00);
        pit.write(0, 0x00); // reload 0 -> 65536
        check(pit.divisor(0) == 65536 && pit.divisor(3) == 0 && pit.divisor(-1) == 0
                  && &pit.channel(3) == &pit.channel(0) && &pit.channel(-1) == &pit.channel(0),
              "Pit8253 ch=0 0x0000 wraps to 65536 and out-of-range channel access stays in bounds");
    }

    std::printf("=== Analog Circuit Verification finished: %d failures ===\n", gFails);
    return gFails;
}
