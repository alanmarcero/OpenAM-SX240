#include "PluginEditor.h"

OpenAmSx240Editor::OpenAmSx240Editor(OpenAmSx240Processor& proc)
    : AudioProcessorEditor(&proc), panel_(proc) {
    addAndMakeVisible(panel_);
    setResizable(true, true);
    getConstrainer()->setFixedAspectRatio(double(sx240ui::Sx240Panel::kLogicalW) /
                                          double(sx240ui::Sx240Panel::kLogicalH));
    setResizeLimits(960, 500, 2160, 1125);
    setSize(1280, 667);
}

void OpenAmSx240Editor::resized() {
    panel_.setBounds(getLocalBounds());
}
