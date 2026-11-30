#pragma once
// LIB-6: File Manager > Missing Media Files, docked at the right of the main view like the reference's (opened from the
// status bar's "Media files are missing" alert, or File > Manage Files > Missing Media Files...).
//
// "N of the referenced files are missing.", the Automatic Search section (Go; Search Folder Yes/No with Set Folder;
// Search Project; Search Library; Sonora's Search on Open), and the list: Name, Location, Candidates. Each row has the
// reference's hot-swap button (here: choose the file by hand) and a disclosure triangle that lists the candidates (click
// one to use it) and where the file is used. A sample dragged from the browser onto a row is used for it (the reference's
// manual repair). Shows UiContext::missingMedia only; AppController does the searching and relinking.

#include "ui/Widget.h"

#include <functional>
#include <set>
#include <vector>

namespace sonora::ui
{

class MissingMediaPanel : public Widget
{
public:
    static constexpr float kWidth = 300.0f;
    static constexpr float kRow = 19.0f;

    void paint(SkCanvas& c, const Theme& t) override;
    void mouseDown(const MouseEvent& e) override;
    bool mouseWheel(const MouseEvent& e) override;
    bool keyPressed(const KeyEvent& k) override;
    void tick() override;
    bool browserDrop(const BrowserDrag& drag, const MouseEvent& e) override;

    // Hit-testing (tests, ui_snapshot): the Go button, a row's line, its hot-swap button and triangle, a candidate line.
    Rect goBounds() const { return go_; }
    Rect rowBounds(int row) const;
    Rect hotSwapBounds(int row) const;
    Rect disclosureBounds(int row) const;
    Rect candidateBounds(int row, int candidate) const;
    void setExpanded(int row, bool expanded);
    bool optionsOpen() const { return optionsOpen_; }

private:
    struct Hit
    {
        Rect area;
        std::function<void()> action;
        bool inList = false; // only where the list shows (scrolled lines may lie under the header)
    };
    struct Line
    {
        int row = -1, candidate = -1; // candidate >= 0: a candidate line of an expanded row; -2: a "used by" line
        Rect area;
    };
    void close();
    int rowAt(float y) const;

    std::vector<Hit> hits_;
    std::vector<Line> lines_;
    std::set<int> expanded_;
    Rect go_;
    float scroll_ = 0, listTop_ = 0, listHeight_ = 0, contentHeight_ = 0;
    bool optionsOpen_ = true;
    bool ascending_ = true;
    int ticks_ = 0;
};

} // namespace sonora::ui
