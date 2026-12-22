/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>

namespace suite
{

// Selectable zero-allocation output stage: Master Volume + Safety Limiter + Stereo Peak/Clip/GR metering.
// Lookahead mode uses a fixed 64-sample ring buffer with transparent attack/release envelope (inspired by
// openWallLimiter) and reports exact latencySamples() so the processor can update PDC outside processBlock().
class SafetyLimiter final
{
public:
    enum class Mode : int
    {
        Off = 0,
        SoftClip = 1,
        Brickwall = 2,
        Lookahead = 3
    };

    static constexpr int kLookaheadSamples = 64;
    static constexpr int kRingSize = 128; // power of two > kLookaheadSamples
    static constexpr int kRingMask = kRingSize - 1;

    void prepare(double sampleRate) noexcept
    {
        sr_ = std::isfinite(sampleRate) ? std::max(8000.0, sampleRate) : 48000.0;
        attackCoeff_ = static_cast<float>(std::exp(-1.0 / std::max(1.0, sr_ * 0.0005)));
        releaseCoeff_ = static_cast<float>(std::exp(-1.0 / std::max(1.0, sr_ * 0.065)));
        gainSmoothCoeff_ = static_cast<float>(std::exp(-1.0 / std::max(1.0, sr_ * 0.004)));
        reset();
    }

    void reset() noexcept
    {
        ringL_.fill(0.0f);
        ringR_.fill(0.0f);
        ringPos_ = 0;
        dqHead_ = 0;
        dqTail_ = 0;
        sampleSeq_ = 0;
        envGain_ = 1.0f;
        prevMode_ = Mode::Off;
        masterGainSmooth_ = targetMasterGain();
        grDb_.store(0.0f, std::memory_order_relaxed);
        peakL_.store(0.0f, std::memory_order_relaxed);
        peakR_.store(0.0f, std::memory_order_relaxed);
        clipHold_.store(false, std::memory_order_relaxed);
    }

    static constexpr Mode effectiveMode(int rawMode, bool zeroLatency) noexcept
    {
        const int clamped = (rawMode < 0) ? 0 : ((rawMode > 3) ? 3 : rawMode);
        if (zeroLatency && clamped == static_cast<int>(Mode::Lookahead))
            return Mode::Brickwall;
        return static_cast<Mode>(clamped);
    }

    static constexpr int latencyForMode(Mode m) noexcept
    {
        return (m == Mode::Lookahead) ? kLookaheadSamples : 0;
    }

    void setMode(Mode m) noexcept
    {
        mode_.store(std::clamp(static_cast<int>(m), 0, 3), std::memory_order_relaxed);
    }
    Mode mode() const noexcept { return static_cast<Mode>(mode_.load(std::memory_order_relaxed)); }

    void setMasterVolumeDb(float db) noexcept
    {
        const float safe = std::isfinite(db) ? std::clamp(db, -60.0f, 12.0f) : 0.0f;
        masterDb_.store(safe, std::memory_order_relaxed);
        masterLin_.store((safe <= -59.5f) ? 0.0f : std::pow(10.0f, safe * 0.05f), std::memory_order_relaxed);
    }
    float masterVolumeDb() const noexcept { return masterDb_.load(std::memory_order_relaxed); }

    void setCeilingDb(float db) noexcept
    {
        const float safe = std::isfinite(db) ? std::clamp(db, -12.0f, 0.0f) : -0.3f;
        ceilingDb_.store(safe, std::memory_order_relaxed);
        ceilingLin_.store(std::pow(10.0f, safe * 0.05f), std::memory_order_relaxed);
    }
    float ceilingDb() const noexcept { return ceilingDb_.load(std::memory_order_relaxed); }

    int latencySamples() const noexcept
    {
        return (mode() == Mode::Lookahead) ? kLookaheadSamples : 0;
    }

    float gainReductionDb() const noexcept { return grDb_.load(std::memory_order_relaxed); }
    float peakL() const noexcept { return peakL_.load(std::memory_order_relaxed); }
    float peakR() const noexcept { return peakR_.load(std::memory_order_relaxed); }
    bool clipped() const noexcept { return clipHold_.load(std::memory_order_relaxed); }
    void clearClip() noexcept { clipHold_.store(false, std::memory_order_relaxed); }

    // Audio thread only: zero allocations, lock-free. right may equal left for mono buffers.
    void process(float *left, float *right, int numSamples) noexcept
    {
        if (left == nullptr || numSamples <= 0)
            return;
        if (right == nullptr)
            right = left;

        const bool stereo = (right != left);
        const Mode activeMode = mode();
        if (activeMode == Mode::Lookahead && prevMode_ != Mode::Lookahead) {
            ringL_.fill(0.0f);
            ringR_.fill(0.0f);
            ringPos_ = 0;
            dqHead_ = 0;
            dqTail_ = 0;
            sampleSeq_ = 0;
            envGain_ = 1.0f;
        }
        prevMode_ = activeMode;
        const float targetGain = masterLin_.load(std::memory_order_relaxed);
        const float ceilingLin = ceilingLin_.load(std::memory_order_relaxed);
        const float softLinearThresh = 0.70f * ceilingLin;
        const float softHeadroom = std::max(1e-5f, ceilingLin - softLinearThresh);
        const float invSoftHeadroom = 1.0f / softHeadroom;

        float maxGr = 1.0f;
        float blkPeakL = 0.0f;
        float blkPeakR = 0.0f;
        bool blkClip = false;

        for (int i = 0; i < numSamples; ++i) {
            masterGainSmooth_ = targetGain + gainSmoothCoeff_ * (masterGainSmooth_ - targetGain);
            float l = sanitize(left[i]) * masterGainSmooth_;
            float r = stereo ? (sanitize(right[i]) * masterGainSmooth_) : l;

            float g = 1.0f;
            if (activeMode == Mode::SoftClip) {
                const float inPeak = std::max(std::abs(l), std::abs(r));
                if (inPeak > softLinearThresh) {
                    l = softClipSample(l, softLinearThresh, softHeadroom, invSoftHeadroom);
                    r = stereo ? softClipSample(r, softLinearThresh, softHeadroom, invSoftHeadroom) : l;
                    const float outPeak = std::max(std::abs(l), std::abs(r));
                    if (inPeak > 1e-6f)
                        g = std::min(1.0f, outPeak / inPeak);
                }
            } else if (activeMode == Mode::Brickwall) {
                const float peak = std::max(std::abs(l), std::abs(r));
                const float desired = (peak > ceilingLin && peak > 1e-6f) ? (ceilingLin / peak) : 1.0f;
                envGain_ = (desired < envGain_)
                               ? desired
                               : (desired + releaseCoeff_ * (envGain_ - desired));
                g = envGain_;
                l = std::clamp(l * g, -ceilingLin, ceilingLin);
                r = stereo ? std::clamp(r * g, -ceilingLin, ceilingLin) : l;
            } else if (activeMode == Mode::Lookahead) {
                ringL_[static_cast<size_t>(ringPos_)] = l;
                ringR_[static_cast<size_t>(ringPos_)] = r;
                const float curPeak = std::max(std::abs(l), std::abs(r));

                const uint64_t curSeq = ++sampleSeq_;
                while (dqHead_ != dqTail_ && dqVal_[(dqTail_ - 1) & kRingMask] <= curPeak)
                    dqTail_ = (dqTail_ - 1) & kRingMask;
                dqVal_[dqTail_] = curPeak;
                dqSeq_[dqTail_] = curSeq;
                dqTail_ = (dqTail_ + 1) & kRingMask;
                const uint64_t minSeq = (curSeq > static_cast<uint64_t>(kLookaheadSamples))
                                            ? (curSeq - static_cast<uint64_t>(kLookaheadSamples))
                                            : 0u;
                while (dqHead_ != dqTail_ && dqSeq_[dqHead_] < minSeq)
                    dqHead_ = (dqHead_ + 1) & kRingMask;
                const float winPeak = (dqHead_ != dqTail_) ? dqVal_[dqHead_] : curPeak;

                const float desired = (winPeak > ceilingLin && winPeak > 1e-6f) ? (ceilingLin / winPeak) : 1.0f;
                const float coeff = (desired < envGain_) ? attackCoeff_ : releaseCoeff_;
                envGain_ = desired + coeff * (envGain_ - desired);
                g = envGain_;

                const int readPos = (ringPos_ - kLookaheadSamples) & kRingMask;
                l = std::clamp(ringL_[static_cast<size_t>(readPos)] * g, -ceilingLin, ceilingLin);
                r = stereo ? std::clamp(ringR_[static_cast<size_t>(readPos)] * g, -ceilingLin, ceilingLin) : l;
                ringPos_ = (ringPos_ + 1) & kRingMask;
            }

            left[i] = l;
            if (stereo)
                right[i] = r;

            maxGr = std::min(maxGr, g);
            const float al = std::abs(l);
            const float ar = std::abs(r);
            blkPeakL = std::max(blkPeakL, al);
            blkPeakR = std::max(blkPeakR, ar);
            if (al >= 0.999f || ar >= 0.999f)
                blkClip = true;
        }

        const float grDb = (maxGr < 0.9999f) ? std::max(-36.0f, 20.0f * std::log10(std::max(1e-5f, maxGr))) : 0.0f;
        grDb_.store(-grDb, std::memory_order_relaxed); // positive dB of reduction for LED meter
        peakL_.store(blkPeakL, std::memory_order_relaxed);
        peakR_.store(blkPeakR, std::memory_order_relaxed);
        if (blkClip)
            clipHold_.store(true, std::memory_order_relaxed);
    }

private:
    // Float32-exact tanh (< 3e-9 error on [-2.5, 2.5], exact std::tanh beyond).
    static float fastTanhF(float x) noexcept
    {
        const float a = std::abs(x);
        if (a <= 2.5f) {
            const float x2 = x * x;
            return x * (135135.0f + x2 * (17325.0f + x2 * (378.0f + x2)))
                     / (135135.0f + x2 * (62370.0f + x2 * (3150.0f + 28.0f * x2)));
        }
        if (a >= 9.0f) return x > 0.0f ? 1.0f : -1.0f;
        return std::tanh(x);
    }

    static float softClipSample(float x, float thresh, float headroom, float invHeadroom) noexcept
    {
        const float ax = std::abs(x);
        if (ax <= thresh)
            return x;
        const float shaped = thresh + headroom * fastTanhF((ax - thresh) * invHeadroom);
        return (x < 0.0f) ? -shaped : shaped;
    }

    static float sanitize(float x) noexcept
    {
        return std::isfinite(x) ? std::clamp(x, -16.0f, 16.0f) : 0.0f;
    }

    float targetMasterGain() const noexcept
    {
        const float db = masterDb_.load(std::memory_order_relaxed);
        return (db <= -59.5f) ? 0.0f : std::pow(10.0f, db * 0.05f);
    }

    double sr_ = 48000.0;
    float attackCoeff_ = 0.95f;
    float releaseCoeff_ = 0.999f;
    float gainSmoothCoeff_ = 0.995f;
    float envGain_ = 1.0f;
    float masterGainSmooth_ = 1.0f;

    std::array<float, kRingSize> ringL_{};
    std::array<float, kRingSize> ringR_{};
    std::array<float, kRingSize> dqVal_{};
    std::array<uint64_t, kRingSize> dqSeq_{};
    int dqHead_ = 0;
    int dqTail_ = 0;
    uint64_t sampleSeq_ = 0;
    int ringPos_ = 0;
    Mode prevMode_ = Mode::Off;

    std::atomic<int> mode_{static_cast<int>(Mode::Brickwall)};
    std::atomic<float> masterDb_{0.0f};
    std::atomic<float> masterLin_{1.0f};
    std::atomic<float> ceilingDb_{-0.3f};
    std::atomic<float> ceilingLin_{0.96605088f};
    std::atomic<float> grDb_{0.0f};
    std::atomic<float> peakL_{0.0f};
    std::atomic<float> peakR_{0.0f};
    std::atomic<bool> clipHold_{false};
};

} // namespace suite
