/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include <juce_core/juce_core.h>
#include <array>
#include <functional>

namespace suite
{

// Dual-slot A/B comparison state holder (A, B, A->B, B->A) with XML serialization
// so both A and B slots survive DAW project save/reload.
class AbCompareSlots final
{
public:
    int activeSlot() const noexcept { return active_; }
    bool isSlotValid(int slot) const noexcept
    {
        return (slot == 0 || slot == 1) && slots_[static_cast<size_t>(slot)].getSize() > 0;
    }

    void captureCurrentIntoActive(const juce::MemoryBlock &current)
    {
        slots_[static_cast<size_t>(active_)] = current;
    }

    template <typename CaptureFn, typename ApplyFn>
    void selectSlot(int targetSlot, CaptureFn &&captureCurrent, ApplyFn &&applyState)
    {
        const int clamped = (targetSlot == 1) ? 1 : 0;
        if (clamped == active_)
            return;
        slots_[static_cast<size_t>(active_)] = captureCurrent();
        active_ = clamped;
        if (slots_[static_cast<size_t>(active_)].getSize() == 0) {
            slots_[static_cast<size_t>(active_)] = slots_[static_cast<size_t>(1 - active_)];
            return;
        }
        applyState(slots_[static_cast<size_t>(active_)]);
    }

    template <typename CaptureFn>
    void copyActiveToOther(CaptureFn &&captureCurrent)
    {
        const juce::MemoryBlock cur = captureCurrent();
        slots_[static_cast<size_t>(active_)] = cur;
        slots_[static_cast<size_t>(1 - active_)] = cur;
    }

    template <typename CaptureFn, typename ApplyFn>
    void copyAtoB(CaptureFn &&captureCurrent, ApplyFn &&applyState)
    {
        if (active_ == 0) {
            const auto a = captureCurrent();
            slots_[0] = a;
            slots_[1] = a;
            return;
        }
        if (slots_[0].getSize() == 0)
            slots_[0] = captureCurrent();
        slots_[1] = slots_[0];
        applyState(slots_[1]);
    }

    template <typename CaptureFn, typename ApplyFn>
    void copyBtoA(CaptureFn &&captureCurrent, ApplyFn &&applyState)
    {
        if (active_ == 1) {
            const auto b = captureCurrent();
            slots_[1] = b;
            slots_[0] = b;
            return;
        }
        if (slots_[1].getSize() == 0)
            slots_[1] = captureCurrent();
        slots_[0] = slots_[1];
        applyState(slots_[0]);
    }

    std::unique_ptr<juce::XmlElement> toXml() const
    {
        auto xml = std::make_unique<juce::XmlElement>("OpenAMAbCompare");
        xml->setAttribute("active", active_);
        if (slots_[0].getSize() > 0)
            xml->setAttribute("slotA", slots_[0].toBase64Encoding());
        if (slots_[1].getSize() > 0)
            xml->setAttribute("slotB", slots_[1].toBase64Encoding());
        return xml;
    }

    void fromXml(const juce::XmlElement *xml)
    {
        if (xml == nullptr || !xml->hasTagName("OpenAMAbCompare"))
            return;
        active_ = (xml->getIntAttribute("active", 0) == 1) ? 1 : 0;
        slots_[0].reset();
        slots_[1].reset();
        const auto a = xml->getStringAttribute("slotA");
        const auto b = xml->getStringAttribute("slotB");
        if (a.isNotEmpty())
            slots_[0].fromBase64Encoding(a);
        if (b.isNotEmpty())
            slots_[1].fromBase64Encoding(b);
    }

private:
    std::array<juce::MemoryBlock, 2> slots_{};
    int active_ = 0;
};

} // namespace suite
