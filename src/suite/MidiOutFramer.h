/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace suite
{

// Zero-allocation streaming MIDI 1.0 byte-to-message framer.
// Handles:
// - Single-byte System Realtime (0xF8..0xFF) interleaved anywhere without breaking SysEx or Running Status
// - Multi-block SysEx messages (0xF0 ... 0xF7) across arbitrary processBlock() boundaries
// - 1-byte (0xF6), 2-byte (0xC0..0xDF, 0xF1, 0xF3), and 3-byte (0x80..0xBF, 0xE0..0xEF, 0xF2) messages
// - Running status for Channel Voice messages (0x80..0xEF)
// Pure C++17 with zero heap allocations and zero JUCE dependency; use pushByteToMidiBuffer() with JUCE.
template <size_t MaxSysexBytes = 8192>
class MidiOutFramer final
{
    static_assert(MaxSysexBytes >= 16, "MaxSysexBytes must be >= 16");

public:
    void reset() noexcept
    {
        inSysex_ = false;
        sysexOverflow_ = false;
        sysexLen_ = 0;
        runningStatus_ = 0;
        msgLen_ = 0;
        expectedLen_ = 0;
    }

    bool isInSysex() const noexcept { return inSysex_; }
    size_t pendingSysexBytes() const noexcept { return sysexLen_; }

    // Pushes one raw MIDI wire byte. Invokes emit(const uint8_t* data, int numBytes, int samplePos)
    // whenever a complete MIDI message is formed.
    template <typename EmitFn>
    void pushByte(uint8_t b, int samplePos, EmitFn &&emit) noexcept
    {
        // System Realtime (0xF8..0xFF): 1-byte, may interleave inside SysEx or channel messages.
        if (b >= 0xF8) {
            const uint8_t rt = b;
            emit(&rt, 1, samplePos);
            return;
        }

        // End of SysEx (0xF7)
        if (b == 0xF7) {
            if (!inSysex_)
                return;
            const bool overflow = sysexOverflow_;
            if (!overflow && sysexLen_ < MaxSysexBytes) {
                sysexBuf_[sysexLen_++] = 0xF7;
                emit(sysexBuf_.data(), static_cast<int>(sysexLen_), samplePos);
            }
            inSysex_ = false;
            sysexOverflow_ = false;
            sysexLen_ = 0;
            return;
        }

        // Start of SysEx (0xF0)
        if (b == 0xF0) {
            inSysex_ = true;
            sysexOverflow_ = false;
            sysexLen_ = 1;
            sysexBuf_[0] = 0xF0;
            runningStatus_ = 0;
            msgLen_ = 0;
            expectedLen_ = 0;
            return;
        }

        // Any other status byte (0x80..0xF6)
        if ((b & 0x80u) != 0) {
            // Non-realtime status byte aborts any unclosed SysEx cleanly.
            inSysex_ = false;
            sysexOverflow_ = false;
            sysexLen_ = 0;
            msgLen_ = 0;

            if (b < 0xF0) {
                runningStatus_ = b;
                expectedLen_ = expectedMessageLength(b);
                msgBuf_[0] = b;
                msgLen_ = 1;
                return;
            }

            // System Common (0xF1..0xF6) cancels running status.
            runningStatus_ = 0;
            expectedLen_ = expectedMessageLength(b);
            if (expectedLen_ == 1) {
                const uint8_t single = b;
                emit(&single, 1, samplePos);
                expectedLen_ = 0;
                return;
            }
            if (expectedLen_ > 1) {
                msgBuf_[0] = b;
                msgLen_ = 1;
            }
            return;
        }

        // Data byte (0x00..0x7F)
        if (inSysex_) {
            if (sysexOverflow_)
                return;
            // Reserve 1 byte for trailing 0xF7.
            if (sysexLen_ + 1 >= MaxSysexBytes) {
                sysexOverflow_ = true;
                return;
            }
            sysexBuf_[sysexLen_++] = b;
            return;
        }

        // Apply running status if a new channel message starts with a data byte.
        if (msgLen_ == 0) {
            if (runningStatus_ == 0)
                return;
            expectedLen_ = expectedMessageLength(runningStatus_);
            if (expectedLen_ < 2)
                return;
            msgBuf_[0] = runningStatus_;
            msgLen_ = 1;
        }

        if (msgLen_ < 3)
            msgBuf_[msgLen_++] = b;

        if (expectedLen_ > 0 && msgLen_ >= expectedLen_) {
            emit(msgBuf_.data(), static_cast<int>(expectedLen_), samplePos);
            msgLen_ = 0;
            if (runningStatus_ == 0)
                expectedLen_ = 0;
        }
    }

    template <typename EmitFn>
    void pushBytes(const uint8_t *data, size_t count, int samplePos, EmitFn &&emit) noexcept
    {
        if (data == nullptr || count == 0)
            return;
        for (size_t i = 0; i < count; ++i)
            pushByte(data[i], samplePos, emit);
    }

    // Convenience helper for JUCE juce::MidiBuffer (uses raw-byte addEvent to avoid MidiMessage heap alloc).
    template <typename MidiBufferT>
    void pushByteToMidiBuffer(uint8_t b, int samplePos, MidiBufferT &midiOut) noexcept
    {
        pushByte(b, samplePos, [&midiOut](const uint8_t *raw, int len, int pos) noexcept {
            midiOut.addEvent(raw, len, pos);
        });
    }

    template <typename MidiBufferT>
    void pushBytesToMidiBuffer(const uint8_t *data, size_t count, int samplePos, MidiBufferT &midiOut) noexcept
    {
        if (data == nullptr || count == 0)
            return;
        for (size_t i = 0; i < count; ++i)
            pushByteToMidiBuffer(data[i], samplePos, midiOut);
    }

private:
    static uint8_t expectedMessageLength(uint8_t status) noexcept
    {
        switch (status & 0xF0u) {
        case 0x80:
        case 0x90:
        case 0xA0:
        case 0xB0:
        case 0xE0:
            return 3;
        case 0xC0:
        case 0xD0:
            return 2;
        default:
            break;
        }
        switch (status) {
        case 0xF1:
        case 0xF3:
            return 2;
        case 0xF2:
            return 3;
        case 0xF6:
            return 1;
        default:
            return 0;
        }
    }

    std::array<uint8_t, MaxSysexBytes> sysexBuf_{};
    size_t sysexLen_ = 0;
    bool inSysex_ = false;
    bool sysexOverflow_ = false;

    std::array<uint8_t, 3> msgBuf_{};
    uint8_t runningStatus_ = 0;
    uint8_t msgLen_ = 0;
    uint8_t expectedLen_ = 0;
};

} // namespace suite
