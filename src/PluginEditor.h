#pragma once

#include "PluginProcessor.h"
#include "ui/Sx240Panel.h"
#include <juce_audio_processors/juce_audio_processors.h>

class OpenAmSx240Editor : public juce::AudioProcessorEditor {
public:
    explicit OpenAmSx240Editor(OpenAmSx240Processor& proc);
    ~OpenAmSx240Editor() override = default;

    void resized() override;
    sx240ui::Sx240Panel& panel() { return panel_; }

private:
    sx240ui::Sx240Panel panel_;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(OpenAmSx240Editor)
};
