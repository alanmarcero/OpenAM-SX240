/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace suite
{

// Lock-free, zero-allocation single-producer / single-consumer ring buffer.
// Capacity must be a power of two >= 2. Safe for UI -> Audio or Audio -> UI command transport.
template <typename T, size_t Capacity>
class SpscRing final
{
    static_assert(Capacity >= 2 && (Capacity & (Capacity - 1)) == 0,
                  "SpscRing Capacity must be a power of two >= 2");

public:
    static constexpr size_t kMask = Capacity - 1;

    bool push(const T &item) noexcept
    {
        const size_t head = head_.load(std::memory_order_relaxed);
        const size_t next = (head + 1) & kMask;
        if (next == tail_.load(std::memory_order_acquire))
            return false;
        slots_[head] = item;
        head_.store(next, std::memory_order_release);
        return true;
    }

    bool pop(T &out) noexcept
    {
        const size_t tail = tail_.load(std::memory_order_relaxed);
        if (tail == head_.load(std::memory_order_acquire))
            return false;
        out = slots_[tail];
        tail_.store((tail + 1) & kMask, std::memory_order_release);
        return true;
    }

    void clear() noexcept
    {
        tail_.store(head_.load(std::memory_order_acquire), std::memory_order_release);
    }

    bool empty() const noexcept
    {
        return tail_.load(std::memory_order_acquire) == head_.load(std::memory_order_acquire);
    }

    size_t sizeApprox() const noexcept
    {
        const size_t h = head_.load(std::memory_order_acquire);
        const size_t t = tail_.load(std::memory_order_acquire);
        return (h - t) & kMask;
    }

private:
    std::array<T, Capacity> slots_{};
    alignas(64) std::atomic<size_t> head_{0};
    alignas(64) std::atomic<size_t> tail_{0};
};

// Wait-free, zero-allocation triple buffer for publishing POD snapshots from Audio thread to UI thread.
// Audio thread writes into writeIdx_ and atomically swaps with readyIdx_ (bit 2 = dirty flag).
// UI thread atomically swaps readIdx_ with readyIdx_ if dirty, guaranteeing tear-free reads with zero locks.
template <typename T>
class TripleBuffer final
{
public:
    TripleBuffer() = default;

    explicit TripleBuffer(const T &initial)
    {
        for (auto &b : buffers_)
            b = initial;
    }

    // Audio thread: obtain mutable write slot, fill, then call publish().
    T &writeSlot() noexcept { return buffers_[writeIdx_]; }

    void publish() noexcept
    {
        const uint8_t prev = ready_.exchange(static_cast<uint8_t>(writeIdx_ | kDirtyBit),
                                             std::memory_order_acq_rel);
        writeIdx_ = static_cast<uint8_t>(prev & kIdxMask);
    }

    void publish(const T &value) noexcept
    {
        buffers_[writeIdx_] = value;
        publish();
    }

    // UI/consumer thread: returns reference to latest snapshot without blocking.
    const T &read() noexcept
    {
        const uint8_t cur = ready_.load(std::memory_order_acquire);
        if ((cur & kDirtyBit) != 0) {
            const uint8_t swapped = ready_.exchange(readIdx_, std::memory_order_acq_rel);
            readIdx_ = static_cast<uint8_t>(swapped & kIdxMask);
        }
        return buffers_[readIdx_];
    }

    // Consumer helper: copies latest snapshot by value.
    T copyLatest() noexcept
    {
        return read();
    }

private:
    static constexpr uint8_t kIdxMask = 0x03;
    static constexpr uint8_t kDirtyBit = 0x04;

    std::array<T, 3> buffers_{};
    uint8_t writeIdx_ = 0;
    uint8_t readIdx_ = 2;
    alignas(64) std::atomic<uint8_t> ready_{1};
};

} // namespace suite
