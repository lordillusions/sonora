#include "ui/views/MissingMediaPanel.h"

#include "ui/BrowserDrag.h"
#include "ui/Controls.h"
#include "ui/Painter.h"
#include "ui/UiContext.h"
#include "gfx/Fonts.h"

#include "include/core/SkCanvas.h"
#include "include/core/SkPaint.h"
#include "include/core/SkPath.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <numeric>

namespace sonora::ui
{

namespace
{
constexpr float kPad = 8.0f, kButtonW = 74.0f, kLocationW = 78.0f, kCountW = 46.0f;

// The reference's hot-swap button: a small magnifying glass in a circle.
void hotSwapGlyph(SkCanvas& c, const Rect& r, SkColor ink)
{
    SkPaint p;
    p.setAntiAlias(true);
    p.setStyle(SkPaint::kStroke_Style);
    p.setColor(ink);
    p.setStrokeWidth(1.2f);
    const float cx = r.centreX(), cy = r.centreY(), radius = std::min(r.w, r.h) * 0.5f - 1;
    c.drawCircle(cx, cy, radius, p);
    const float lens = radius * 0.42f;
    c.drawCircle(cx - 0.6f, cy - 0.6f, lens, p);
    p.setStrokeWidth(1.6f);
    p.setStrokeCap(SkPaint::kRound_Cap);
    c.drawLine(cx - 0.6f + lens * 0.7f, cy - 0.6f + lens * 0.7f, cx + radius * 0.55f, cy + radius * 0.55f, p);
}

// The "missing" badge beside a name: an exclamation mark in a grey disc.
void missingBadge(SkCanvas& c, const Rect& r, SkColor disc, SkColor ink)
{
    SkPaint p;
    p.setAntiAlias(true);
    p.setColor(disc);
    c.drawCircle(r.centreX(), r.centreY(), std::min(r.w, r.h) * 0.5f, p);
    paint::text(c, "!", r, ink, r.h * 0.8f, Align::Centre, true);
}

std::string thousands(int n)
{
    auto text = std::to_string(n);
    for (int i = (int) text.size() - 3; i > 0; i -= 3) text.insert((size_t) i, ",");
    return text;
}
} // namespace

void MissingMediaPanel::close()
{
    auto& x = ctx();
    x.missingMediaOpen = false;
    if (parent()) parent()->layout();
    if (x.layoutChanged) x.layoutChanged();
    if (x.requestRepaint) x.requestRepaint();
}

void MissingMediaPanel::tick()
{
    if (visible && ctx().missingMedia.searching && ++ticks_ % 6 == 0) repaint(); // the scanned-files count
}

void MissingMediaPanel::setExpanded(int row, bool expanded)
{
    if (expanded) expanded_.insert(row);
    else expanded_.erase(row);
    repaint();
}

Rect MissingMediaPanel::rowBounds(int row) const
{
    for (const auto& line : lines_)
        if (line.row == row && line.candidate == -1) return line.area;
    return {};
}

Rect MissingMediaPanel::hotSwapBounds(int row) const
{
    const auto r = rowBounds(row);
    return r.isEmpty() ? r : Rect{r.x + 4, r.y + 2, r.h - 4, r.h - 4};
}

Rect MissingMediaPanel::disclosureBounds(int row) const
{
    const auto r = rowBounds(row);
    return r.isEmpty() ? r : Rect{r.x + r.h + 4, r.y, 14, r.h};
}

Rect MissingMediaPanel::candidateBounds(int row, int candidate) const
{
    for (const auto& line : lines_)
        if (line.row == row && line.candidate == candidate) return line.area;
    return {};
}

int MissingMediaPanel::rowAt(float y) const
{
    for (const auto& line : lines_)
        if (line.candidate == -1 && y >= line.area.y && y < line.area.bottom()) return line.row;
    return -1;
}

void MissingMediaPanel::paint(SkCanvas& c, const Theme& t)
{
    hits_.clear();
    lines_.clear();
    auto& x = ctx();
    const auto& v = x.missingMedia;
    const SkColor ink = t.color("ControlForeground"), dim = t.color("TextDisabled"), frame = t.color("ControlContrastFrame");
    const float fs = t.metrics.fontSize, small = t.metrics.smallFontSize;
    auto r = localBounds();
    paint::fillRounded(c, r, cornerRadius, t.color("SurfaceBackground"));

    // Title bar: close button and the view's name.
    {
        auto bar = r.removeFromTop(26);
        const Rect closeBox{bar.x, bar.y, 26, 26};
        paint::text(c, juce::String::fromUTF8("\xc3\x97").toStdString(), closeBox, ink, fs + 5, Align::Centre);
        paint::line(c, closeBox.right(), bar.y, closeBox.right(), bar.bottom(), frame);
        hits_.push_back({closeBox, [this] { close(); }});
        paint::text(c, "Missing Media Files", bar.reduced(kPad, 0).translated(26, 0).withWidth(bar.w - 26 - 2 * kPad), ink, fs + 1,
                    Align::Left, true);
        paint::line(c, r.x, bar.bottom(), r.right(), bar.bottom(), frame);
    }
    r = r.reduced(kPad, 0);
    r.removeFromTop(6);

    // Summary.
    {
        std::string text;
        if (v.searching) text = "Searching... " + thousands(v.scanned) + " files";
        else if (v.missing > 0)
            text = std::to_string(v.missing) + " of the referenced files " + (v.missing == 1 ? "is" : "are") + " missing.";
        else text = v.referenced > 0 ? "All referenced files are available." : "This set references no sample files.";
        paint::text(c, text, r.removeFromTop(kRow), ink, fs);
        if (! v.result.empty() && ! v.searching) paint::text(c, v.result, r.removeFromTop(kRow - 3), dim, small);
        r.removeFromTop(6);
    }

    // Automatic Search.
    {
        auto line = r.removeFromTop(kRow + 2);
        const Rect triangleBox{line.x, line.y, 14, line.h};
        ctl::triangle(c, triangleBox.centreX(), line.centreY(), 8, 7, optionsOpen_ ? ctl::Dir::Down : ctl::Dir::Right, ink);
        hits_.push_back({{line.x, line.y, 140, line.h}, [this] { optionsOpen_ = ! optionsOpen_; }});
        paint::text(c, "Automatic Search", {line.x + 18, line.y, 140, line.h}, ink, fs);
        go_ = {line.right() - kButtonW - 6, line.y + 2, 62, line.h - 4};
        ctl::toggle(c, t, go_, v.searching ? "Stop" : "Go", v.searching, t.color("ChosenDefault"));
        hits_.push_back({go_, [&x] { if (x.missingMediaSearch) x.missingMediaSearch(); }});
    }
    auto option = [&](const char* label, bool on, std::function<void()> change) {
        auto line = r.removeFromTop(kRow + 4);
        paint::text(c, label, line.translated(18, 0), ink, fs);
        const Rect button{line.right() - kButtonW - 6, line.y + 3, kButtonW, line.h - 6};
        ctl::toggle(c, t, button, on ? "Yes" : "No", on, t.color("ChosenAlert"));
        hits_.push_back({button, [&x, flip = std::move(change)] {
                             flip();
                             if (x.missingMediaOptionsChanged) x.missingMediaOptionsChanged();
                         }});
    };
    if (optionsOpen_)
    {
        r.removeFromTop(4);
        option("Search Folder", v.searchFolderOn, [&x] { x.missingMedia.searchFolderOn = ! x.missingMedia.searchFolderOn; });
        paint::text(c, v.searchFolder.empty() ? std::string("No folder set") : v.searchFolder, r.removeFromTop(kRow), v.searchFolder.empty() ? dim : ink,
                    fs, Align::Centre);
        {
            auto line = r.removeFromTop(kRow + 2);
            const Rect button{line.x + 18, line.y + 2, std::min(200.0f, line.w - 24), line.h - 4};
            ctl::toggle(c, t, button, "Set Folder", false, t.color("ChosenDefault"));
            hits_.push_back({button, [&x] { if (x.missingMediaSetFolder) x.missingMediaSetFolder(); }});
        }
        r.removeFromTop(8);
        option("Search Project", v.searchProjectOn, [&x] { x.missingMedia.searchProjectOn = ! x.missingMedia.searchProjectOn; });
        option("Search Library", v.searchLibraryOn, [&x] { x.missingMedia.searchLibraryOn = ! x.missingMedia.searchLibraryOn; });
        option("Search on Open", v.searchOnOpen, [&x] { x.missingMedia.searchOnOpen = ! x.missingMedia.searchOnOpen; });
    }
    r.removeFromTop(6);
    paint::line(c, 0, r.y, width(), r.y, frame);

    // The list: header, then one line per file (and its candidates / uses when unfolded).
    auto list = Rect{0, r.y + 1, width(), height() - r.y - 1};
    {
        auto head = list.removeFromTop(kRow + 3);
        paint::fill(c, head, t.color("SurfaceArea"));
        auto cols = head.reduced(kPad, 0);
        const auto count = cols.removeFromRight(kCountW);
        const auto location = cols.removeFromRight(kLocationW);
        const auto name = cols.translated(40, 0).withWidth(cols.w - 40);
        paint::text(c, "Name", name, ink, fs);
        ctl::triangle(c, name.right() - 8, head.centreY(), 7, 6, ascending_ ? ctl::Dir::Up : ctl::Dir::Down, ink);
        hits_.push_back({name, [this] { ascending_ = ! ascending_; }});
        paint::line(c, location.x - 3, head.y + 3, location.x - 3, head.bottom() - 3, frame);
        paint::text(c, "Location", location, ink, fs);
        paint::line(c, count.x - 3, head.y + 3, count.x - 3, head.bottom() - 3, frame);
        paint::text(c, "Candidates", count, ink, fs);
    }
    listTop_ = list.y;
    listHeight_ = list.h;
    std::vector<int> order((size_t) v.rows.size());
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
        const auto& ra = v.rows[(size_t) a];
        const auto& rb = v.rows[(size_t) b];
        if (ra.resolved != rb.resolved) return ! ra.resolved; // still missing first
        const auto na = juce::String::fromUTF8(ra.name.c_str()), nb = juce::String::fromUTF8(rb.name.c_str());
        const int cmp = na.compareNatural(nb);
        return ascending_ ? cmp < 0 : cmp > 0;
    });
    float content = 0;
    for (int index : order)
    {
        content += kRow;
        if (expanded_.count(index))
        {
            const auto& row = v.rows[(size_t) index];
            content += (float) std::max<size_t>(1, row.candidates.size()) * kRow + (float) row.uses.size() * kRow;
        }
    }
    contentHeight_ = content;
    scroll_ = std::clamp(scroll_, 0.0f, std::max(0.0f, content - list.h));
    c.save();
    c.clipRect(list.sk());
    float y = list.y - scroll_;
    const SkColor alt = paint::withAlpha(t.color("SurfaceArea"), 120);
    int stripe = 0;
    for (int index : order)
    {
        const auto& row = v.rows[(size_t) index];
        const Rect line{0, y, width(), kRow};
        lines_.push_back({index, -1, line});
        if (stripe++ % 2 == 1) paint::fill(c, line, alt);
        auto cols = line.reduced(kPad - 4, 0);
        const auto count = cols.removeFromRight(kCountW).translated(-4, 0);
        const auto location = cols.removeFromRight(kLocationW).translated(-4, 0);
        const Rect swap{cols.x, line.y + 2, kRow - 4, kRow - 4};
        hotSwapGlyph(c, swap, row.resolved ? dim : ink);
        hits_.push_back({swap, [&x, index] { if (x.missingMediaLocate) x.missingMediaLocate(index); }, true});
        const bool open = expanded_.count(index) > 0;
        const Rect disclosure{swap.right() + 4, line.y, 14, kRow};
        ctl::triangle(c, disclosure.centreX(), line.centreY(), 7, 7, open ? ctl::Dir::Down : ctl::Dir::Right, ink);
        hits_.push_back({disclosure, [this, index, open] { setExpanded(index, ! open); }, true});
        Rect name{disclosure.right() + 4, line.y, location.x - disclosure.right() - 8, kRow};
        if (! row.resolved)
        {
            const Rect badge{name.right() - 13, line.y + 3, 13, 13};
            missingBadge(c, badge, dim, t.color("SurfaceBackground"));
            name.w -= 17;
        }
        paint::text(c, row.name, name, row.resolved ? dim : ink, fs);
        paint::text(c, row.location, location, row.resolved ? dim : ink, fs);
        paint::text(c, std::to_string(row.candidates.size()), count, row.resolved ? dim : ink, fs);
        y += kRow;
        if (open)
        {
            auto sub = [&](int candidate) {
                const Rect area{0, y, width(), kRow};
                lines_.push_back({index, candidate, area});
                y += kRow;
                return Rect{disclosure.right() + 4, area.y, width() - disclosure.right() - 4 - kPad, kRow};
            };
            if (row.candidates.empty())
                paint::text(c, row.resolved ? row.foundPath : "No candidates. Expected at " + row.expectedPath, sub(-3), dim, small);
            for (size_t k = 0; k < row.candidates.size(); ++k)
            {
                const auto& candidate = row.candidates[k];
                auto area = sub((int) k);
                const bool used = row.resolved && candidate.path == row.foundPath;
                std::string checks;
                if (candidate.crcMatches) checks = "same content";
                else if (candidate.sizeMatches) checks = "same size";
                if (candidate.dateMatches) checks += checks.empty() ? "same date" : ", date";
                const auto label = checks.empty() ? std::string("other file") : checks;
                const float w = std::min(area.w * 0.4f, gfx::measureText(label, small) + 6);
                paint::text(c, label, area.removeFromRight(w), candidate.crcMatches ? ink : dim, small, Align::Right);
                paint::text(c, (used ? "\xe2\x97\x8f " : "\xe2\x97\x8b ") + candidate.path, area, used ? ink : dim, small, Align::Left, used);
                hits_.push_back({{0, area.y, width(), kRow}, [&x, index, k] {
                                     if (x.missingMediaChoose) x.missingMediaChoose(index, (int) k);
                                 }, true});
            }
            for (const auto& use : row.uses) paint::text(c, "Used by " + use, sub(-2), dim, small);
        }
    }
    if (v.rows.empty())
        paint::text(c, v.missing > 0 ? "" : "Nothing is missing.", {kPad, list.y + 4, list.w - 2 * kPad, kRow}, dim, fs);
    c.restore();
    paint::stroke(c, localBounds(), frame);
}

void MissingMediaPanel::mouseDown(const MouseEvent& e)
{
    for (auto it = hits_.rbegin(); it != hits_.rend(); ++it) // later hits (list lines) sit over earlier ones
    {
        if (! it->area.contains(e.x, e.y)) continue;
        if (it->inList && (e.y < listTop_ || e.y >= listTop_ + listHeight_)) continue; // scrolled out of the list
        auto action = it->action; // may rebuild hits_
        action();
        repaint();
        return;
    }
    if (e.y < listTop_) return;
    if (const int row = rowAt(e.y); row >= 0 && e.clicks >= 2) setExpanded(row, expanded_.count(row) == 0);
}

bool MissingMediaPanel::mouseWheel(const MouseEvent& e)
{
    scroll_ = std::clamp(scroll_ - e.wheelDeltaY * 60.0f, 0.0f, std::max(0.0f, contentHeight_ - listHeight_));
    repaint();
    return true;
}

bool MissingMediaPanel::keyPressed(const KeyEvent& k)
{
    if (! ctx().missingMediaOpen) return false;
    if (k.keyCode == juce::KeyPress::escapeKey) { close(); return true; }
    return false;
}

bool MissingMediaPanel::browserDrop(const BrowserDrag& drag, const MouseEvent& e)
{
    // The reference's manual repair: a file dropped on a row is used for it (it does not check that it is the same file).
    if (drag.kind != BrowserDrag::Kind::Sample) return false;
    const int row = rowAt(e.y);
    auto& x = ctx();
    if (row < 0 || ! x.missingMediaUseFile) return false;
    x.missingMediaUseFile(row, drag.files.empty() ? drag.value : drag.files.front());
    return true;
}

} // namespace sonora::ui
