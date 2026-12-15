#include "PluginEditor.h"

OpenAmSx240Editor::OpenAmSx240Editor(OpenAmSx240Processor& proc)
    : AudioProcessorEditor(&proc), panel_(proc) {
    addAndMakeVisible(panel_);
    setResizable(true, true);
    getConstrainer()->setFixedAspectRatio(double(sx240ui::Sx240Panel::kLogicalW) /
                                          double(sx240ui::Sx240Panel::kLogicalH));
    setResizeLimits(896, 403, 1920, 864);
    setSize(sx240ui::Sx240Panel::kLogicalW, sx240ui::Sx240Panel::kLogicalH);
}

void OpenAmSx240Editor::resized() {
    panel_.setBounds(getLocalBounds());
}
