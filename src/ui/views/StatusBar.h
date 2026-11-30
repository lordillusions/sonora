#pragma once
#include "ui/Widget.h"

namespace sonora::ui
{
class DetailView;
class StatusBar : public Widget
{
public:
    DetailView* detailView = nullptr;
    void paint(SkCanvas&, const Theme&) override;
    void mouseDown(const MouseEvent&) override;
    void mouseDrag(const MouseEvent&) override;
    void mouseUp(const MouseEvent&) override;
    bool mouseWheel(const MouseEvent&) override;
    void tick() override;
private:
    Rect navigationBounds() const;
    Rect overviewBounds() const;
    Rect mixerBounds() const;
    void navigate(float x);
    Rect messageBounds() const;
    // LIB-6: the reference's orange "Media files are missing" alert in the message field while files are missing and the
    // Missing Media Files view is closed. A newer status message shows for a few seconds, then the alert returns.
    bool showsMissingAlert() const;
    std::string alertSeenText_;
    double alertMessageUntil_ = 0;
    int logIndex_ = -1;
    bool dragging_ = false;
};
} // namespace sonora::ui
