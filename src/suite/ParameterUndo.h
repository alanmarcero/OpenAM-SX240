/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include <juce_core/juce_core.h>
#include <cstdint>
#include <vector>

namespace suite
{

// Coalesced snapshot undo/redo manager for synth state (knob drags, toggles, patch loads, randomizes).
// Header-only C++17; lives on the message/UI thread.
class StateUndoManager final
{
public:
    static constexpr size_t kMaxHistory = 64;
    static constexpr int64_t kCoalesceWindowMs = 350;

    void reset(const juce::MemoryBlock &initialState)
    {
        history_.clear();
        history_.push_back(initialState);
        cursor_ = 0;
        lastPushMs_ = 0;
        lastGroupTag_.clear();
    }

    // Call whenever a user gesture modifies state. Consecutive edits with the same non-empty groupTag
    // within kCoalesceWindowMs coalesce into the top snapshot so continuous knob drags undo in one step.
    void pushSnapshot(const juce::MemoryBlock &state, const juce::String &groupTag = {})
    {
        if (state.getSize() == 0)
            return;
        if (!history_.empty() && history_[cursor_] == state)
            return;

        const int64_t nowMs = juce::Time::getMillisecondCounterHiRes() > 0.0
                                  ? static_cast<int64_t>(juce::Time::getMillisecondCounterHiRes())
                                  : juce::Time::currentTimeMillis();

        // Drop redo branch if we are in the middle of history
        if (cursor_ + 1 < history_.size())
            history_.resize(cursor_ + 1);

        const bool coalesce = groupTag.isNotEmpty()
                              && groupTag == lastGroupTag_
                              && cursor_ > 0
                              && (nowMs - lastPushMs_) <= kCoalesceWindowMs;
        if (coalesce) {
            history_[cursor_] = state;
            lastPushMs_ = nowMs;
            return;
        }

        history_.push_back(state);
        if (history_.size() > kMaxHistory) {
            history_.erase(history_.begin());
        }
        cursor_ = history_.size() - 1;
        lastGroupTag_ = groupTag;
        lastPushMs_ = nowMs;
    }

    bool canUndo() const noexcept { return cursor_ > 0 && !history_.empty(); }
    bool canRedo() const noexcept { return !history_.empty() && (cursor_ + 1 < history_.size()); }
    size_t depth() const noexcept { return history_.size(); }

    bool undo(juce::MemoryBlock &outState)
    {
        if (!canUndo())
            return false;
        --cursor_;
        outState = history_[cursor_];
        lastGroupTag_.clear();
        return true;
    }

    bool redo(juce::MemoryBlock &outState)
    {
        if (!canRedo())
            return false;
        ++cursor_;
        outState = history_[cursor_];
        lastGroupTag_.clear();
        return true;
    }

private:
    std::vector<juce::MemoryBlock> history_;
    size_t cursor_ = 0;
    int64_t lastPushMs_ = 0;
    juce::String lastGroupTag_;
};

} // namespace suite
