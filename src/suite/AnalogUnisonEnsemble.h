/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace suite
{

// Zero-allocation multi-voice Analog Unison stage for subtractive instruments.
// Anchors the low fundamental band dead-center via a ZDF Body split while stacking
// 2..12 decorrelated, Hermite-interpolated detuned voices with per-card analog
// pitch wander, tone/gain trims, concave equal-power stereo pan, and bus saturation.
class AnalogUnisonEnsemble final
{
public:
    static constexpr int kMaxVoices = 12;
    static constexpr int kBufSize = 16384;
    static constexpr int kBufMask = kBufSize - 1;

    struct Params
    {
        bool enabled = false;
        int model = 1;         // 0 = Classic, 1 = Analog (60% detune), 2 = Analog (full detune)
        int voices = 4;        // 2..12
        float detuneCents = 14.0f; // 0..50 cents
        float spread = 0.70f;  // 0..1 stereo width
        float body = 1.0f;     // 0..1 fundamental center anchor
        float vintage = 1.0f;  // 0..1 per-card analog wander & component trim
    };

    static float trim(uint32_t card, uint32_t lane) noexcept
    {
        uint32_t x = (card + 1u) * 0x9e3779b9u + (lane + 1u) * 0x85ebca6bu;
        x = (x ^ (x >> 16)) * 0x7feb352du;
        x = (x ^ (x >> 15)) * 0x846ca68bu;
        x ^= x >> 16;
        return static_cast<float>(x >> 8) * (1.0f / 8388608.0f) - 1.0f;
    }

    static float panPos(int slot, int count) noexcept
    {
        if (count <= 1)
            return 0.0f;
        if (count == 2)
            return slot == 0 ? -0.70710678f : 0.70710678f;
        const int pairs = (count - 1) / 2;
        if (slot == 0 || slot > pairs * 2)
            return 0.0f;
        const int pair = (slot + 1) / 2;
        const float width = std::sqrt(static_cast<float>(pair) / static_cast<float>(pairs));
        return ((slot ^ pair) & 1) ? width : -width;
    }

    static float centerShare(float count, float body) noexcept
    {
        const float sides = std::max(1.0f, count - 1.0f);
        const float maximum = std::max(0.72f, sides / (sides + 0.85f));
        return (1.0f - body) / count + body * maximum;
    }

    static float wander(uint32_t card, double seconds) noexcept
    {
        const double phase = seconds * (0.65 + 0.20 * static_cast<double>(trim(card, 16u)))
                           + 0.5 * (1.0 + static_cast<double>(trim(card, 17u)));
        const auto epoch = static_cast<uint32_t>(phase);
        const float t = static_cast<float>(phase - static_cast<double>(epoch));
        const float a = trim(card, 18u + epoch);
        const float b = trim(card, 19u + epoch);
        return a + t * t * (3.0f - 2.0f * t) * (b - a);
    }

    void prepare(double sampleRate) noexcept
    {
        sr_ = (std::isfinite(sampleRate) && sampleRate >= 8000.0 && sampleRate <= 384000.0)
            ? static_cast<float>(sampleRate)
            : 48000.0f;
        invSr_ = 1.0f / sr_;
        const float g = std::tan(3.14159265f * std::min(210.0f, 0.25f * sr_) * invSr_);
        bodyG_ = g;
        bodyR_ = 1.41421356f;
        bodyH_ = 1.0f / (1.0f + bodyR_ * g + g * g);
        smoothAlpha_ = 1.0f - std::exp(-1.0f / std::max(1.0f, 0.008f * sr_));
        reset();
    }

    void reset() noexcept
    {
        bufL_.fill(0.0f);
        bufR_.fill(0.0f);
        toneL_.fill(0.0f);
        toneR_.fill(0.0f);
        for (int i = 0; i < kMaxVoices; ++i) {
            const auto c = static_cast<uint32_t>(i);
            lfoPhase1_[static_cast<size_t>(i)] = 0.5f + 0.5f * trim(c, 20u);
            lfoPhase2_[static_cast<size_t>(i)] = 0.5f + 0.5f * trim(c, 21u);
        }
        writePos_ = 0;
        mixSmooth_ = 0.0f;
        detuneSmooth_ = 0.0f;
        spreadSmooth_ = 0.0f;
        sumDrive_ = 0.0f;
        lp1L_ = bp1L_ = lp1R_ = bp1R_ = 0.0f;
        timeSec_ = 0.0;
    }

    void process(float *left, float *right, int numSamples, const Params &p) noexcept
    {
        if (left == nullptr || numSamples <= 0)
            return;
        if (right == nullptr)
            right = left;

        const int count = std::clamp(p.voices, 2, kMaxVoices);
        const bool active = p.enabled && p.voices >= 2;
        if (!active && mixSmooth_ < 1e-5f && sumDrive_ <= 0.0f)
            return;

        const float modelScale = (p.model == 1) ? 0.60f : 1.0f;
        const float analogAmt = (p.model > 0) ? std::clamp(p.vintage, 0.0f, 1.0f) : 0.0f;
        const float bodyAmt = (p.model > 0) ? std::clamp(p.body, 0.0f, 1.0f) : 0.0f;
        const float targetMix = active ? 1.0f : 0.0f;
        const float targetDet = std::clamp(p.detuneCents, 0.0f, 60.0f) * modelScale;
        const float targetSpr = std::clamp(p.spread, 0.0f, 1.0f);

        const float nFloat = static_cast<float>(count);
        const float share = (bodyAmt > 0.0f) ? centerShare(nFloat, bodyAmt) : (1.0f / nFloat);
        const float centerWeight = std::sqrt(share);
        const float sideWeight = std::sqrt(std::max(0.0f, (1.0f - share) / std::max(1.0f, nFloat - 1.0f)));

        float cardGainL[kMaxVoices]{};
        float cardGainR[kMaxVoices]{};
        float baseDelaySamp[kMaxVoices]{};
        float rate1[kMaxVoices]{};
        float rate2[kMaxVoices]{};
        float toneCoeff[kMaxVoices]{};

        // Prime-like millisecond base offsets keep every card phase-decorrelated from note 1.
        static constexpr float kBaseMs[kMaxVoices] = {
            0.0f, 4.37f, 6.83f, 9.71f, 12.29f, 15.11f, 17.89f, 20.53f, 23.17f, 25.91f, 28.43f, 31.09f
        };

        for (int s = 0; s < count; ++s) {
            const auto card = static_cast<uint32_t>(s);
            const float w = (s == 0) ? centerWeight : sideWeight;
            const float vcaTrim = 1.0f + 0.045f * analogAmt * trim(card, 9u);
            const float pan = std::clamp(panPos(s, count) * targetSpr, -1.0f, 1.0f);
            const float ang = (pan + 1.0f) * 0.78539816f;
            cardGainL[s] = w * vcaTrim * std::cos(ang) * 1.41421356f;
            cardGainR[s] = w * vcaTrim * std::sin(ang) * 1.41421356f;
            baseDelaySamp[s] = kBaseMs[s] * 0.001f * sr_;
            const float stepMag = (count <= 2)
                ? (s == 0 ? 0.32f : 0.68f)
                : (static_cast<float>(s) / static_cast<float>(count - 1));
            rate1[s] = (0.38f + 0.52f * stepMag + 0.09f * trim(card, 3u)) * invSr_;
            rate2[s] = (0.81f + 0.74f * stepMag + 0.11f * trim(card, 4u)) * invSr_;
            toneCoeff[s] = std::clamp(0.18f + 0.08f * analogAmt * trim(card, 2u), 0.06f, 0.32f);
        }

        const float sumStep = 0.18f / std::max(1.0f, 0.005f * sr_);
        float wanderMod[kMaxVoices]{};
        for (int s = 1; s < count; ++s)
            wanderMod[s] = analogAmt * wander(static_cast<uint32_t>(s), timeSec_);

        for (int i = 0; i < numSamples; ++i) {
            if ((i & 31) == 0 && i > 0) {
                const double tNow = timeSec_ + static_cast<double>(i) * static_cast<double>(invSr_);
                for (int s = 1; s < count; ++s)
                    wanderMod[s] = analogAmt * wander(static_cast<uint32_t>(s), tNow);
            }

            mixSmooth_ += (targetMix - mixSmooth_) * smoothAlpha_;
            detuneSmooth_ += (targetDet - detuneSmooth_) * smoothAlpha_;
            spreadSmooth_ += (targetSpr - spreadSmooth_) * smoothAlpha_;

            const float dryL = std::isfinite(left[i]) ? left[i] : 0.0f;
            const float dryR = std::isfinite(right[i]) ? right[i] : 0.0f;

            // ZDF 2-pole SVF splits low fundamental anchor (center-locked) from upper harmonics.
            const float hpL = (dryL - (bodyR_ + bodyG_) * bp1L_ - lp1L_) * bodyH_;
            const float v1L = bodyG_ * hpL;
            const float bpL = v1L + bp1L_;
            bp1L_ = bpL + v1L;
            const float v2L = bodyG_ * bpL;
            const float lowL = v2L + lp1L_;
            lp1L_ = lowL + v2L;

            const float hpR = (dryR - (bodyR_ + bodyG_) * bp1R_ - lp1R_) * bodyH_;
            const float v1R = bodyG_ * hpR;
            const float bpR = v1R + bp1R_;
            bp1R_ = bpR + v1R;
            const float v2R = bodyG_ * bpR;
            const float lowR = v2R + lp1R_;
            lp1R_ = lowR + v2R;

            const float hiInL = dryL - bodyAmt * lowL;
            const float hiInR = dryR - bodyAmt * lowR;
            const float lowMono = 0.5f * (lowL + lowR);
            const float anchoredLowL = bodyAmt * (spreadSmooth_ * lowMono + (1.0f - spreadSmooth_) * lowL);
            const float anchoredLowR = bodyAmt * (spreadSmooth_ * lowMono + (1.0f - spreadSmooth_) * lowR);

            bufL_[static_cast<size_t>(writePos_)] = hiInL;
            bufR_[static_cast<size_t>(writePos_)] = hiInR;

            // Depth in samples scaled so instantaneous pitch excursion matches detuneSmooth_ cents.
            const float depthSamp = (std::exp2(detuneSmooth_ / 1200.0f) - 1.0f) * sr_ * 0.24f
                                  + analogAmt * 0.00028f * sr_;

            float accL = hiInL * cardGainL[0];
            float accR = hiInR * cardGainR[0];

            for (int s = 1; s < count; ++s) {
                float ph1 = lfoPhase1_[static_cast<size_t>(s)] + rate1[s];
                if (ph1 >= 1.0f) ph1 -= 1.0f;
                lfoPhase1_[static_cast<size_t>(s)] = ph1;

                float ph2 = lfoPhase2_[static_cast<size_t>(s)] + rate2[s];
                if (ph2 >= 1.0f) ph2 -= 1.0f;
                lfoPhase2_[static_cast<size_t>(s)] = ph2;

                const float tri1 = (ph1 < 0.5f) ? (4.0f * ph1 - 1.0f) : (3.0f - 4.0f * ph1);
                const float sin2 = std::sin(ph2 * 6.28318531f);
                const float mod = 0.64f * tri1 + 0.24f * sin2 + 0.12f * wanderMod[s];
                const float delay = std::clamp(baseDelaySamp[s] + depthSamp * mod,
                                               2.0f, static_cast<float>(kBufSize - 8));

                float tapL = readHermite(bufL_, writePos_, delay);
                float tapR = readHermite(bufR_, writePos_, delay);

                // Subtle per-card analog HF dispersion so stacked voices never form identical combs.
                toneL_[static_cast<size_t>(s)] += toneCoeff[s] * (tapL - toneL_[static_cast<size_t>(s)]);
                toneR_[static_cast<size_t>(s)] += toneCoeff[s] * (tapR - toneR_[static_cast<size_t>(s)]);
                const float tilt = 0.14f * analogAmt * trim(static_cast<uint32_t>(s), 5u);
                tapL += tilt * (tapL - toneL_[static_cast<size_t>(s)]);
                tapR += tilt * (tapR - toneR_[static_cast<size_t>(s)]);

                // Cross-blend input stereo slightly on opposing cards so mono sources spread wide.
                const float monoTap = 0.5f * (tapL + tapR);
                const float srcL = tapL + 0.35f * spreadSmooth_ * (monoTap - tapL);
                const float srcR = tapR + 0.35f * spreadSmooth_ * (monoTap - tapR);
                accL += srcL * cardGainL[s];
                accR += srcR * cardGainR[s];
            }

            writePos_ = (writePos_ + 1) & kBufMask;

            float wetL = anchoredLowL + accL;
            float wetR = anchoredLowR + accR;

            sumDrive_ = std::clamp(sumDrive_ + ((active && p.model > 0) ? sumStep : -sumStep), 0.0f, 0.18f);
            if (sumDrive_ > 0.0f) {
                wetL /= std::sqrt(1.0f + sumDrive_ * wetL * wetL);
                wetR /= std::sqrt(1.0f + sumDrive_ * wetR * wetR);
            }

            left[i] = dryL + mixSmooth_ * (wetL - dryL);
            right[i] = dryR + mixSmooth_ * (wetR - dryR);
        }

        timeSec_ += static_cast<double>(numSamples) * static_cast<double>(invSr_);
    }

private:
    static float readHermite(const std::array<float, kBufSize> &buf, int writePos, float delaySamp) noexcept
    {
        const int dInt = static_cast<int>(delaySamp);
        const float frac = delaySamp - static_cast<float>(dInt);
        const int i0 = (writePos - dInt + kBufSize) & kBufMask;
        const int im1 = (i0 + 1) & kBufMask;
        const int i1 = (i0 - 1 + kBufSize) & kBufMask;
        const int i2 = (i0 - 2 + kBufSize) & kBufMask;
        const float ym1 = buf[static_cast<size_t>(im1)];
        const float y0 = buf[static_cast<size_t>(i0)];
        const float y1 = buf[static_cast<size_t>(i1)];
        const float y2 = buf[static_cast<size_t>(i2)];
        const float c0 = y0;
        const float c1 = 0.5f * (y1 - ym1);
        const float c2 = ym1 - 2.5f * y0 + 2.0f * y1 - 0.5f * y2;
        const float c3 = 0.5f * (y2 - ym1) + 1.5f * (y0 - y1);
        return ((c3 * frac + c2) * frac + c1) * frac + c0;
    }

    float sr_ = 48000.0f;
    float invSr_ = 1.0f / 48000.0f;
    float bodyG_ = 0.013f;
    float bodyR_ = 1.41421356f;
    float bodyH_ = 0.98f;
    float smoothAlpha_ = 0.0026f;

    std::array<float, kBufSize> bufL_{};
    std::array<float, kBufSize> bufR_{};
    std::array<float, kMaxVoices> lfoPhase1_{};
    std::array<float, kMaxVoices> lfoPhase2_{};
    std::array<float, kMaxVoices> toneL_{};
    std::array<float, kMaxVoices> toneR_{};
    int writePos_ = 0;
    float mixSmooth_ = 0.0f;
    float detuneSmooth_ = 0.0f;
    float spreadSmooth_ = 0.0f;
    float sumDrive_ = 0.0f;
    float lp1L_ = 0.0f, bp1L_ = 0.0f, lp1R_ = 0.0f, bp1R_ = 0.0f;
    double timeSec_ = 0.0;
};

} // namespace suite
