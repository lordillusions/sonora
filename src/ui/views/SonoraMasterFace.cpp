#include "ui/views/SonoraMasterFace.h"

#include "ui/MasterPresetMenu.h"

#include "include/core/SkPathBuilder.h"
#include "include/effects/SkGradientShader.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace sonora::ui
{
namespace
{
constexpr const char* kShort[]{"EQ", "DYNAMICS", "STABILIZER", "CLARITY", "IMPACT", "LOW END", "EXCITER", "IMAGER", "MAXIMIZER"};
constexpr const char* kTiny[]{"EQ", "Dynamics", "Stabilizer", "Clarity", "Impact", "Low End", "Exciter", "Imager", "MAX"};
constexpr const char* kAbout[]{
    "Eight bands: bells, shelves, cuts and vintage shapes, in stereo, mid/side or left/right.",
    "Up to four bands of compression and limiting with one curve per band.",
    "Pulls the spectrum towards a target curve, or only cuts what sticks out.",
    "Flattens the masking that builds up over time and opens the mix.",
    "Shapes the attack against the sustain in four bands.",
    "Sharpens or smooths the contrast between the notes and the rumble of the low end.",
    "Harmonics in up to four bands, seven characters.",
    "Stereo width in up to four bands, with a stereoizer for narrow material.",
    "Loudness against a ceiling: six limiting modes, true peak, soft clip, upward lift."};
constexpr Rect kDisplay{16, 148, 906, 251}, kMeters{934, 148, 230, 251};
constexpr Rect plot{38, 186, 858, 183};
constexpr SkColor hues[]{0xff69e3d2, 0xff8db4ff, 0xffb59cff, 0xff77dcff, 0xffffaa76, 0xffff8299,
                         0xffffcb71, 0xff93e7b3, 0xff5fe2d0};
constexpr SkColor paper = 0xffe3edf8, muted = 0xff98abc0, surface = 0xff161e29, edge = 0xff2c3948;

SkPaint gradient(float y, float bottom, SkColor top, SkColor end)
{
    const SkPoint ends[]{{0, y}, {0, bottom}};
    const SkColor colours[]{top, end};
    auto p = pro::fill(top);
    p.setShader(SkGradientShader::MakeLinear(ends, colours, nullptr, 2, SkTileMode::kClamp));
    return p;
}

void panel(SkCanvas& c, Rect box, SkColor tint = surface)
{
    c.drawRoundRect(box.sk(), 8, 8, gradient(box.y, box.bottom(), tint, 0xff101620));
    pro::roundedStroke(c, box, 8, edge, 1);
}

std::string upper(std::string s)
{
    for (auto& ch : s) ch = (char) std::toupper((unsigned char) ch);
    return s;
}

std::string format(const char* pattern, double value)
{
    char buffer[96];
    std::snprintf(buffer, sizeof buffer, pattern, value);
    return buffer;
}

float xOf(const Rect& r, double hz) { return r.x + r.w * (float) (std::log10(hz / 20.) / 3.); }

void grid(SkCanvas& c, const Rect& r, float rangeDb)
{
    for (double hz : {50., 100., 200., 500., 1000., 2000., 5000., 10000.})
    {
        const float x = xOf(r, hz);
        c.drawLine(x, r.y, x, r.y + r.h, pro::stroke(pro::kLineSoft, 1));
        pro::text(c, hz >= 1000 ? format("%.0fk", hz / 1000) : format("%.0f", hz), {x - 20, r.bottom() + 6, 40, 12}, muted, 10);
    }
    if (rangeDb <= 0) return;
    for (float db : {-rangeDb * .5f, 0.f, rangeDb * .5f})
    {
        const float y = r.y + r.h * .5f - db / rangeDb * r.h * .5f;
        c.drawLine(r.x, y, r.x + r.w, y, pro::stroke(std::abs(db) < .01f ? pro::kLine : pro::kLineSoft, 1));
        pro::text(c, format("%+.0f", db), {r.x + 4, y - 12, 30, 11}, pro::kFaint, 9, Align::Left);
    }
}

template <typename Value>
void curve(SkCanvas& c, const Rect& r, float rangeDb, SkColor colour, Value&& dbAt)
{
    SkPathBuilder p;
    constexpr int points = 220;
    for (int i = 0; i < points; ++i)
    {
        const double hz = 20. * std::pow(1000., (double) i / (points - 1));
        const float y = r.y + r.h * .5f - std::clamp((float) dbAt(hz) / rangeDb, -1.f, 1.f) * r.h * .5f;
        if (i == 0) p.moveTo(xOf(r, hz), y);
        else p.lineTo(xOf(r, hz), y);
    }
    c.drawPath(p.detach(), pro::stroke(colour, 2));
}
} // namespace

SonoraMasterFace::SonoraMasterFace(devices::SonoraMaster& device) : ProFace(device, kFull, kCompact, kAccent), master_(device), assist_(MasterAssistJob::forDevice(device)) {}

int SonoraMasterFace::pages() const { return module_ == M::Eq ? 8 : module_ == M::Dyn ? 4 : 1; }

void SonoraMasterFace::choose(int module, int page)
{
    dragBand_ = -1;
    module_ = std::clamp(module, 0, M::moduleCount - 1);
    page_ = std::clamp(page, 0, pages() - 1);
    rebuild();
}

std::vector<int> SonoraMasterFace::shownParameters() const
{
    const int first = master_.firstParameter(module_) + 1, count = master_.parameterCount(module_) - 1;
    std::vector<int> shown;
    // The equaliser and the dynamics show their shared controls and one band; a band's ids start with its number.
    const int perBand = module_ == M::Eq ? 6 : module_ == M::Dyn ? 10 : 0, bands = pages();
    const int shared = perBand ? count - perBand * bands : count;
    for (int i = 0; i < shared; ++i) shown.push_back(first + i);
    for (int i = 0; i < perBand; ++i) shown.push_back(first + shared + page_ * perBand + i);
    if ((int) shown.size() > kPerPage) shown.resize((size_t) kPerPage);
    return shown;
}

std::vector<int> SonoraMasterFace::chainOrder() const
{
    int order[M::moduleCount];
    master_.order(order);
    return {order, order + M::moduleCount};
}

void SonoraMasterFace::moveModule(int module, int by)
{
    int order[M::moduleCount];
    master_.order(order);
    for (int i = 0; i < M::moduleCount; ++i)
        if (order[i] == module && i + by >= 0 && i + by < M::moduleCount)
        {
            std::swap(order[i], order[i + by]);
            master_.setOrder(order);
            rebuild();
            return;
        }
}

void SonoraMasterFace::presetApplied(const devices::MasterPresetResult& r)
{
    presetStatus_ = masterPresetSummary(r);
    presetNotes_.clear();
    for (const auto& note : r.notes) presetNotes_ += (presetNotes_.empty() ? "" : "  ·  ") + note;
    // Show the first module the preset uses.
    if (r.ok)
        for (const int module : chainOrder())
            if (master_.getParameter(master_.enableIndex(module)) >= .5f) { module_ = module; page_ = 0; break; }
    rebuild();
}

void SonoraMasterFace::build(Layout layout)
{
    const bool compact = layout == Layout::Compact;
    builtActive_ = assist_->active();
    builtReady_ = assist_->ready();
    builtMode_ = (int) value(master_.find("MaxMode"));
    const Rect primary = compact ? Rect{10, 8, 91, 28} : Rect{236, 14, 104, 30};
    const Rect secondary = compact ? Rect{107, 8, 88, 28} : Rect{346, 14, 94, 30};
    if (builtReady_)
    {
        auto& apply = addButton(primary, "APPLY", [this] {
            if (! assist_->ready()) return;
            assist_->decide(master_, true);
            choose(M::Max);
        }, "Apply the suggested chain to this device");
        apply.lit = [] { return true; };
        addButton(secondary, "DISCARD", [this] { assist_->decide(master_, false); rebuild(); },
                  "Keep the current settings");
    }
    else
    {
        auto& button = addButton(primary, builtActive_ ? "CANCEL" : "ASSIST", [this] {
            presetStatus_.clear();
            presetNotes_.clear();
            assist_->showMenu(master_, [this, alive = faceLifetime()]() -> M* { return alive.expired() ? nullptr : &master_; });
        }, "Choose a genre and play eight seconds. Review the suggested chain before applying.");
        button.lit = [] { return true; };
        button.colour = builtActive_ ? kReduce : kAccent;
        if (! builtActive_)
            addButton(secondary, "PRESETS", [this] {
                showMasterPresetMenu(master_, projectTempo, faceLifetime(), [this](const devices::MasterPresetResult& r) { presetApplied(r); });
            }, "Load a mastering preset").textSize = 11;
    }
    if (compact)
    {
        for (int i = 0; i < M::moduleCount; ++i)
        {
            auto& toggle = addToggle({10 + 111.f * (float) (i % 3), 49 + 39.f * (float) (i / 3), 106, 32},
                                     master_.enableIndex(i), kTiny[i], std::string(M::moduleName(i)) + " · " + kAbout[i]);
            toggle.colour = hues[i];
            toggle.textSize = 11.5f;
        }
        const char* ids[]{"MaxMode", "MaxGain", "MaxCeiling", "MaxCharacter"};
        const char* labels[]{"MODE", "GAIN", "CEILING", "CHARACTER"};
        for (int i = 0; i < 4; ++i)
            addKnob({354 + 94.f * (float) i, 48, 92, 110}, master_.find(ids[i]), labels[i], "Maximizer").colour = i == 2 ? kReduce : kAccent;
        addButton({201, 8, 78, 28}, "EDIT", [this] { if (onOpenWindow) onOpenWindow(); }, "Open Sonora Master in its own window").textSize = 11;
        return;
    }
    // Tabs in processing order (MAS-10h); the arrows move the chosen module along the chain.
    master_.order(builtOrder_);
    addButton({452, 14, 30, 30}, "‹", [this] { moveModule(module_, -1); }, "Move the chosen module earlier in the chain").textSize = 13;
    addButton({486, 14, 30, 30}, "›", [this] { moveModule(module_, 1); }, "Move the chosen module later in the chain").textSize = 13;
    for (int slot = 0; slot < M::moduleCount; ++slot)
    {
        const int i = builtOrder_[slot];
        const float x = 16 + 128.f * (float) slot;
        auto& tab = addButton({x, 58, 122, 46}, kShort[i], [this, i] { choose(i); }, std::string(M::moduleName(i)) + ": " + kAbout[i]);
        tab.lit = [this, i] { return module_ == i; };
        tab.textSize = 11;
        addToggle({x, 104, 122, 31}, master_.enableIndex(i), "ON", std::string("Switch ") + M::moduleName(i) + ". A module that is off adds no latency.");
    }
    if (module_ == M::Eq)
    {
        auto& area = addArea(plot, "Drag a node to set frequency and gain. A drag activates that band.");
        area.down = [this](const MouseEvent& e) {
            dragBand_ = -1;
            float best = 15;
            for (int i = 0; i < 8; ++i)
            {
                const int base = master_.firstParameter(M::Eq) + 3 + 6 * i;
                const float distance = std::hypot(e.x - xOf(plot, value(base + 2)),
                    e.y - plot.centreY() + value(base + 3) * plot.h / 60);
                if (distance < best) { best = distance; dragBand_ = i; }
            }
        };
        area.drag = [this](const MouseEvent& e) { moveBand(e); };
    }
    if (module_ == M::Max)
    {
        for (int i = 0; i < 2; ++i)
        {
            auto& button = addButton({366 + (float) i * 105, 154, 101, 23}, i ? "Spectrum" : "History",
                [this, i] { showSpectrum_ = i != 0; }, "View output spectrum or output peak and reduction history");
            button.lit = [this, i] { return showSpectrum_ == (i != 0); };
            button.textSize = 11;
        }
        const int mode = master_.find("MaxMode");
        for (int i = 0; i < 6; ++i)
        {
            auto& option = addSegment({32 + 103.f * (float) (i % 3), 454 + 37.f * (float) (i / 3), 98, 32},
                mode, (float) i, info(mode).choices[(size_t) i], "Choose the limiter algorithm");
            option.textSize = 12;
        }
        if (builtMode_ >= 2 && builtMode_ <= 4)
        {
            const char* styles[]{"Pumping", "Balanced", "Crisp", "Clipping"};
            const char* spectral[]{"Classic", "Modern", "Transient"};
            const bool iv = builtMode_ == 3;
            for (int i = 0; i < (iv ? 3 : 4); ++i)
            {
                const Rect box = iv ? Rect{32 + 103.f * (float) i, 578, 98, 37}
                    : Rect{32 + 154.f * (float) (i % 2), 566 + 36.f * (float) (i / 2), 149, 31};
                auto& option = addSegment(box, master_.find("MaxStyle"), (float) i, iv ? spectral[i] : styles[i], "Limiter style");
                option.colour = hues[1];
                option.textSize = 12;
            }
        }
        const auto knob = [this](Rect r, const char* id, const char* label, SkColor tint) {
            const int index = master_.find(id);
            auto& k = addKnob(r, index, label, info(index).name);
            k.bipolar = info(index).minValue < 0 && info(index).maxValue > 0;
            k.colour = tint;
        };
        knob({384, 465, 144, 174}, "MaxGain", "GAIN", kAccent);
        knob({542, 465, 144, 174}, "MaxCeiling", "CEILING", kReduce);
        knob({708, 451, 100, 102}, "MaxCharacter", "CHARACTER", hues[1]);
        knob({822, 451, 100, 102}, "MaxLink", "STEREO LINK", hues[1]);
        knob({708, 555, 100, 102}, "MaxUpward", "UPWARD", hues[2]);
        knob({822, 555, 100, 102}, "MaxSoftClipMix", "CLIP MIX", hues[2]);
        addToggle({958, 455, 180, 28}, master_.find("MaxTruePeak"), "TRUE PEAK", "Detect inter-sample peaks");
        addToggle({958, 493, 180, 28}, master_.find("MaxSoftClip"), "SOFT CLIP", "Round the peaks before limiting");
        addSegments({958, 539, 180, 96}, master_.find("MaxSoftClipMode"), {}, true, 4, "Soft clip strength");
        return;
    }
    if (module_ == M::Imp || module_ == M::Img || module_ == M::Exc || module_ == M::Lef)
    {
        auto& area = addArea(plot, "Drag a band vertically to change its setting.");
        area.down = [this](const MouseEvent& e) {
            const float hz = 20 * std::pow(1000.f, (e.x - plot.x) / plot.w);
            dragBand_ = -1;
            if (module_ == M::Lef)
            {
                if (hz >= value(master_.find("LefLowHz")) && hz <= value(master_.find("LefHighHz")))
                    dragBand_ = master_.find("LefContrast");
                return;
            }
            const std::string prefix = module_ == M::Imp ? "Imp" : module_ == M::Img ? "Img" : "Exc";
            const int bands = module_ == M::Imp ? 4 : std::clamp((int) value(master_.find(prefix + "Bands")), 1, 4);
            for (int i = 1; i <= bands; ++i)
                if (i == bands || hz <= value(master_.find(prefix + "X" + std::to_string(i))))
                {
                    dragBand_ = master_.find(prefix + (module_ == M::Img ? "Width" : "Amount") + std::to_string(i));
                    return;
                }
        };
        area.drag = [this](const MouseEvent& e) {
            if (dragBand_ >= 0)
                setValue(dragBand_, (plot.centreY() - e.y) * (module_ == M::Exc ? 15.f : 1.f) / (.41f * plot.h));
        };
    }
    if (pages() > 1)
        for (int b = 0; b < pages(); ++b)
        {
            auto& cell = addButton({30 + 70.f * (float) b, 416, 66, 23}, (module_ == M::Eq ? "BAND " : "BAND ") + std::to_string(b + 1),
                                   [this, b] { choose(module_, b); }, "Show this band's controls");
            cell.lit = [this, b] { return page_ == b; };
            cell.textSize = 9.5f;
        }
    const auto shown = shownParameters();
    const int rows = shown.size() > 12 ? 2 : 1;
    const int cols = ((int) shown.size() + rows - 1) / rows;
    const float spacing = std::min(174.f, 1136.f / (float) cols);
    for (size_t k = 0; k < shown.size(); ++k)
    {
        const int param = shown[k];
        const auto& p = info(param);
        const float x = 590 + ((float) ((int) k % cols) - .5f * (float) cols) * spacing;
        const float y = rows == 1 ? 477.f : 447 + 108.f * (float) ((int) k / cols);
        const float h = rows == 1 ? std::min(168.f, spacing + 23) : 96.f;
        const auto label = upper(p.name);
        if (p.isToggle)
        {
            // A lit button: the names are too long for the kit's switch at this width.
            auto& b = addButton({x + 3, y + h * .5f - 19, spacing - 6, 31}, label, [this, param] { setValue(param, value(param) >= .5f ? 0.f : 1.f); }, p.name);
            b.lit = [this, param] { return value(param) >= .5f; };
            b.textSize = 9;
            b.colour = hues[module_];
        }
        else
        {
            auto& knob = addKnob({x + 3, y, spacing - 6, h}, param, label, p.name + (p.unit.empty() ? "" : " (" + p.unit + ")"));
            knob.bipolar = p.minValue < 0 && p.maxValue > 0;
            knob.small = rows > 1 || spacing < 118 || (! p.choices.empty() && spacing < 146);
            knob.colour = hues[module_];
            if (module_ == M::Img && k >= 4 && k <= 7) knob.colour = hues[(k - 3) % 4];
            if (module_ == M::Imp && k < 4) knob.colour = hues[(k + 1) % 4];
            if (module_ == M::Exc && k >= 7) knob.colour = hues[(1 + (k - 7) / 3) % 4];
        }
    }
}

bool SonoraMasterFace::animate()
{
    const bool running = ! master_.isBypassed();
    const auto on = [&](int module) { return running && master_.getParameter(master_.enableIndex(module)) >= .5f; };
    const float max = on(M::Max) ? master_.maximizerReduction() : 0.f;
    float dyn = 0;
    if (on(M::Dyn))
        for (int b = 0; b < 4; ++b) dyn = std::max(dyn, -master_.dynamics().gainReduction(b));
    maximizer_ = std::max(max, maximizer_ - .5f);
    dynamics_ = std::max(dyn, dynamics_ - .5f);
    assist_->poll(&master_);
    if (assist_->active() != builtActive_ || assist_->ready() != builtReady_ ||
        (module_ == M::Max && builtMode_ != (int) value(master_.find("MaxMode")))) rebuild();
    int order[M::moduleCount];
    master_.order(order);
    if (layoutMode() == Layout::Full && ! std::equal(order, order + M::moduleCount, builtOrder_)) rebuild();
    if (layoutMode() == Layout::Full)
        spectrum_.update(master_.outputTap, 1. / 30);
    peaks_[(size_t) historyAt_] = std::max(spectrum_.levels()[0], spectrum_.levels()[1]);
    history_[(size_t) historyAt_] = max;
    historyAt_ = (historyAt_ + 1) % kHistory;
    return true;
}

std::string SonoraMasterFace::idleHelp() const
{
    if (! presetNotes_.empty()) return presetNotes_;
    return std::string(M::moduleName(module_)) + ": " + kAbout[module_];
}

void SonoraMasterFace::paintMeters(SkCanvas& c, const Rect& r, bool labels)
{
    const float values[]{dynamics_, maximizer_};
    const char* names[]{"DYNAMICS", "MAXIMIZER"};
    const float w = r.w / 2;
    for (int i = 0; i < 2; ++i)
    {
        Rect column{r.x + w * (float) i + 6, r.y, w - 12, r.h};
        if (labels)
        {
            pro::text(c, names[i], {column.x, column.y, column.w, 14}, pro::kDim, 9.5f, Align::Centre, true);
            pro::text(c, format(values[i] < .05f ? "%.1f dB" : "-%.1f dB", values[i]), {column.x, column.y + column.h - 16, column.w, 14}, kReduce, 11, Align::Centre, true);
            column = {column.x, column.y + 20, column.w, column.h - 42};
        }
        const Rect bar{column.x + column.w * .5f - 9, column.y, 18, column.h};
        pro::well(c, bar, 3);
        const float fill = std::clamp(values[i] / 12.f, 0.f, 1.f) * bar.h;
        if (fill > .5f) pro::rounded(c, {bar.x + 2, bar.y + 2, bar.w - 4, std::max(1.f, fill - 2)}, 2, kReduce);
    }
}

void SonoraMasterFace::mouseUp(const MouseEvent& e)
{
    const int band = dragBand_;
    dragBand_ = -1;
    ProFace::mouseUp(e);
    if (module_ == M::Eq && band >= 0 && band < 8 && band != page_) choose(M::Eq, band);
}

void SonoraMasterFace::moveBand(const MouseEvent& e)
{
    if (dragBand_ < 0) return;
    const int index = master_.firstParameter(M::Eq) + 3 + 6 * dragBand_;
    setValue(index, 1);
    setValue(index + 2, 20 * std::pow(1000.f, std::clamp((e.x - plot.x) / plot.w, 0.f, 1.f)));
    setValue(index + 3, (plot.centreY() - e.y) * 60 / plot.h);
}

void SonoraMasterFace::paintControl(SkCanvas& c, const Control& control, int index)
{
    const auto r = control.r;
    if (control.kind == Kind::Knob && ! control.small && r.h < 130)
    {
        // Keep short dials legible even when the pointer is horizontal.
        const auto colour = control.colour ? control.colour : kAccent;
        const float radius = std::min(30.f, (r.h - 39) * .5f);
        pro::knob(c, r.centreX(), r.y + radius + 1, radius, normalised(control), colour, control.bipolar, false, false);
        pro::text(c, valueText(control.param, value(control.param)), {r.x, r.y + 2 * radius + 3, r.w, 17},
            paper, 13, Align::Centre, true);
        pro::text(c, control.label, {r.x, r.y + 2 * radius + 22, r.w, 14}, muted, 10.5f, Align::Centre, true);
        return;
    }
    if (layoutMode() != Layout::Full || r.y < 55 || r.y > 135)
    {
        ProFace::paintControl(c, control, index);
        return;
    }
    const int slot = (int) ((r.x - 16) / 128);
    const int id = builtOrder_[slot];
    const auto tint = hues[id];
    const bool lit = value(master_.enableIndex(id)) > .5f, hot = hovered() == index;
    if (control.kind == Kind::Toggle)
    {
        const float x = r.x + 19, y = r.centreY();
        const auto pen = pro::stroke(lit || hot ? tint : muted, 1.6f);
        c.drawArc(SkRect::MakeXYWH(x - 6, y - 6, 12, 12), -56, 292, false, pen);
        c.drawLine(x, y - 8, x, y - 1, pen);
        pro::text(c, lit ? "ACTIVE" : "OFF", {x + 14, r.y, 74, r.h}, lit ? tint : muted, 10, Align::Left, true);
        return;
    }
    const Rect tile{r.x, r.y, r.w, 77};
    panel(c, tile, paint::mix(surface, tint, id == module_ ? .26f : hot ? .16f : .035f));
    if (id == module_ || hot) pro::roundedStroke(c, tile, 8, tint, 1.4f);
    const float x = r.x + 12, y = r.y + 17;
    pro::text(c, "0" + std::to_string(slot + 1), {r.right() - 30, r.y + 7, 19, 14}, id == module_ ? tint : muted, 10, Align::Right, true);
    // Small line symbols identify the module even after reordering.
    const auto pen = pro::stroke(tint, 1.65f);
    SkPathBuilder path;
    switch (id)
    {
        case M::Eq: path.moveTo(x, y + 4).cubicTo(x + 12, y + 4, x + 9, y - 7, x + 17, y - 7)
            .cubicTo(x + 25, y - 7, x + 22, y + 4, x + 34, y + 4); break;
        case M::Dyn: path.moveTo(x, y + 7).lineTo(x + 14, y - 3).lineTo(x + 33, y - 7); break;
        case M::Stab: case M::Clar:
            for (int i = 0; i < 9; ++i)
            {
                const float at = x + 4 * (float) i, h = id == M::Clar ? 2 + (float) i * .7f : 3 + (float) ((i * 7) % 5);
                c.drawLine(at, y - h, at, y + h, pen);
            }
            break;
        case M::Imp: path.moveTo(x, y + 3).lineTo(x + 6, y + 3).lineTo(x + 9, y - 8)
            .lineTo(x + 13, y + 7).lineTo(x + 18, y - 4).lineTo(x + 23, y + 3).lineTo(x + 34, y + 3); break;
        case M::Lef: path.moveTo(x, y - 6).lineTo(x + 10, y - 6).cubicTo(x + 22, y - 6, x + 14, y + 6, x + 26, y + 6)
            .lineTo(x + 34, y + 6); break;
        case M::Exc: path.moveTo(x, y + 6).lineTo(x + 10, y - 6).lineTo(x + 10, y + 6)
            .lineTo(x + 20, y - 6).lineTo(x + 20, y + 6).lineTo(x + 30, y - 6); break;
        case M::Img: c.drawCircle(x + 10, y, 7, pen); c.drawCircle(x + 21, y, 7, pen); break;
        default: path.moveTo(x, y + 7).lineTo(x + 11, y - 4).lineTo(x + 34, y - 4);
            c.drawLine(x, y - 8, x + 34, y - 8, pen); break;
    }
    c.drawPath(path.detach(), pen);
    pro::text(c, kShort[id], {x, r.y + 27, 106, 17}, paper, 11, Align::Left, true);
}

void SonoraMasterFace::paintDisplay(SkCanvas& c, const Rect& area)
{
    panel(c, area);
    const auto tint = hues[module_];
    const bool on = value(master_.enableIndex(module_)) >= .5f;
    const auto line = on ? tint : muted;
    const Rect r = plot;
    pro::text(c, M::moduleName(module_), {34, 155, 200, 22}, paper, 15, Align::Left, true);
    pro::text(c, on ? "ACTIVE" : "MODULE OFF", {776, 155, 122, 22}, line, 10, Align::Right, true);
    const auto param = [this](const std::string& id) { return value(master_.find(id)); };
    const auto spectrum = [&](Rect box) {
        const auto& data = spectrum_.curve();
        SkPathBuilder path;
        path.moveTo(box.x, box.bottom());
        for (size_t i = 0; i < data.size(); ++i)
            path.lineTo(box.x + box.w * (float) i / (float) (data.size() - 1), box.y + box.h * std::clamp(-data[i] / 90, 0.f, 1.f));
        path.lineTo(box.right(), box.bottom());
        const auto shape = path.detach();
        c.drawPath(shape, gradient(box.y, box.bottom(), 0x9956c8e8, 0x163783cf));
        c.drawPath(shape, pro::stroke(0xff6296c2, 1.3f));
    };
    const auto legend = [&](const std::string& s) {
        pro::text(c, s, {235, 155, 520, 22}, muted, 11, Align::Centre);
    };
    if (module_ == M::Max)
    {
        if (showSpectrum_)
        {
            grid(c, r, 0);
            for (int i = 0; i <= 6; ++i)
            {
                const float y = r.y + r.h * (float) i / 6;
                c.drawLine(r.x, y, r.right(), y, pro::stroke(edge, 1));
                pro::text(c, std::to_string(-15 * i), {r.x - 21, y - 6, 20, 12}, muted, 9, Align::Right);
            }
            spectrum(r);
            return;
        }
        pro::text(c, "Peak", {614, 155, 45, 22}, tint, 11, Align::Left, true);
        pro::text(c, "Reduction", {665, 155, 96, 22}, kReduce, 11, Align::Left, true);
        for (int i = 0; i < 13; ++i)
        {
            const float x = r.x + (float) i * r.w / 12;
            c.drawLine(x, r.y, x, r.bottom(), pro::stroke(edge, .7f));
        }
        const auto yAt = [&](float db) { return r.y - db * r.h / 36; };
        for (int i = 0; i <= 6; ++i)
        {
            const float y = yAt(-6.f * (float) i);
            c.drawLine(r.x, y, r.right(), y, pro::stroke(edge, 1));
            pro::text(c, std::to_string(-6 * i), {r.x - 21, y - 6, 20, 12}, muted, 9, Align::Right);
        }
        SkPathBuilder trace, reduction;
        trace.moveTo(r.x, r.bottom());
        reduction.moveTo(r.x, r.y);
        for (int i = 0; i < kHistory; ++i)
        {
            const size_t j = (size_t) ((historyAt_ + i) % kHistory);
            const float x = r.x + r.w * (float) i / (kHistory - 1);
            trace.lineTo(x, yAt(std::clamp(20 * std::log10(std::max(1.e-6f, peaks_[j])), -36.f, 0.f)));
            reduction.lineTo(x, yAt(-std::clamp(history_[j], 0.f, 36.f)));
        }
        trace.lineTo(r.right(), r.bottom());
        reduction.lineTo(r.right(), r.y);
        const auto peaks = trace.detach(), gr = reduction.detach();
        c.drawPath(peaks, gradient(r.y, r.bottom(), 0x9953dfcb, 0x0f3289d7));
        c.drawPath(peaks, pro::stroke(tint, 1.5f));
        c.drawPath(gr, gradient(r.y, r.bottom(), 0x70ffb364, 0x18e2754b));
        c.drawPath(gr, pro::stroke(kReduce, 1.4f));
        const float ceiling = yAt(param("MaxCeiling"));
        for (float x = r.x; x < r.right() - 5; x += 9) c.drawLine(x, ceiling, x + 4, ceiling, pro::stroke(0xffe78493, 1));
        pro::text(c, "CEILING   " + valueText(master_.find("MaxCeiling"), param("MaxCeiling")), {r.x, 374, 185, 18}, 0xffe791a3, 10, Align::Left, true);
        pro::text(c, "NOW", {r.right() - 45, 374, 45, 18}, muted, 10, Align::Right, true);
        if (*std::max_element(peaks_.begin(), peaks_.end()) <= 0)
        {
            pro::text(c, valueText(master_.find("MaxMode"), param("MaxMode")), {r.x, r.centreY() - 36, r.w, 37}, paper, 26, Align::Centre, true);
            pro::text(c, "Play audio to monitor output and limiting", {r.x, r.centreY() + 8, r.w, 21}, muted, 12);
        }
        return;
    }
    if (module_ == M::Dyn)
    {
        legend("Output spectrum    /    Band " + std::to_string(page_ + 1) + " transfer");
        Rect graph{r.x, r.y, r.w - 230, r.h};
        grid(c, graph, 0);
        spectrum(graph);
        const Rect q{r.right() - r.h, r.y, r.h, r.h};
        for (int i = 0; i <= 4; ++i)
        {
            const float d = (float) i * q.h / 4;
            c.drawLine(q.x + d, q.y, q.x + d, q.bottom(), pro::stroke(edge, 1));
            c.drawLine(q.x, q.y + d, q.right(), q.y + d, pro::stroke(edge, 1));
        }
        c.drawLine(q.x, q.bottom(), q.right(), q.y, pro::stroke(muted, 1));
        const int base = master_.find("Dyn" + std::to_string(page_ + 1) + "Thresh");
        dsp::master::Dynamics::Band band;
        band.threshold = value(base);
        band.ratio = value(base + 1);
        band.limThreshold = value(base + 2);
        band.limRatio = value(base + 3);
        band.knee = value(base + 4);
        SkPathBuilder p;
        for (int i = 0; i <= 120; ++i)
        {
            const float in = -60.f + .5f * (float) i, out = in + dsp::master::Dynamics::curveDb(band, in);
            const float x = q.x + q.w * (in + 60) / 60, y = q.bottom() - q.h * std::clamp((out + 60) / 60, 0.f, 1.f);
            if (! i) p.moveTo(x, y);
            else p.lineTo(x, y);
        }
        c.drawPath(p.detach(), pro::stroke(tint, 2));
        pro::text(c, "−60 dB                  INPUT                   0", {q.x, 373, q.w, 16}, muted, 10);
        return;
    }
    const bool spectral = module_ == M::Stab || module_ == M::Clar;
    grid(c, r, module_ == M::Eq ? 30.f : spectral ? 12.f : 0.f);
    spectrum(r);
    if (module_ == M::Eq)
    {
        legend("Output spectrum    /    EQ response    •    Drag band nodes");
        curve(c, r, 30, line, [this](double hz) { return master_.eqMagnitudeDb(hz); });
        for (int i = 0; i < 8; ++i)
        {
            const int base = master_.firstParameter(M::Eq) + 3 + 6 * i;
            const float x = xOf(r, value(base + 2)), y = r.centreY() - value(base + 3) * r.h / 60;
            const bool enabled = value(base) >= .5f;
            c.drawCircle(x, y, 10, pro::fill(enabled ? hues[i] : surface));
            c.drawCircle(x, y, 10, pro::stroke(hues[i], i == page_ ? 2 : 1));
            pro::text(c, std::to_string(i + 1), {x - 9, y - 8, 18, 16}, enabled ? surface : hues[i], 10, Align::Centre, true);
        }
    }
    else if (spectral)
    {
        legend("Output spectrum    /    Applied gain");
        constexpr int points = 220;
        float hz[points], db[points];
        for (int i = 0; i < points; ++i) hz[i] = 20.f * std::pow(1000.f, (float) i / (points - 1));
        if (module_ == M::Stab) master_.stabilizer().gains(db, hz, points);
        else master_.clarity().gains(db, hz, points);
        SkPathBuilder p;
        for (int i = 0; i < points; ++i)
        {
            const float y = r.centreY() - std::clamp((on ? db[i] : 0.f) / 12.f, -1.f, 1.f) * r.h * .5f;
            if (i == 0) p.moveTo(r.x, y);
            else p.lineTo(xOf(r, hz[i]), y);
        }
        c.drawPath(p.detach(), pro::stroke(line, 2));
    }
    else
    {
        const bool focus = module_ == M::Lef;
        const std::string prefix = module_ == M::Img ? "Img" : module_ == M::Imp ? "Imp" : "Exc";
        const int bands = focus ? 1 : module_ == M::Imp ? 4 : std::clamp((int) param(prefix + "Bands"), 1, 4);
        legend(focus ? "Output spectrum    /    Focus range" : module_ == M::Img ? "Output spectrum    /    Width" :
               module_ == M::Imp ? "Output spectrum    /    Impact" : "Output spectrum    /    Exciter drive");
        float left = focus ? xOf(r, param("LefLowHz")) : r.x;
        for (int i = 0; i < bands; ++i)
        {
            const auto id = std::to_string(i + 1);
            const float right = focus ? xOf(r, param("LefHighHz")) : i + 1 == bands ? r.right() : xOf(r, param(prefix + "X" + id));
            const auto color = hues[(i + 1) % 4];
            const auto key = focus ? "LefContrast" : prefix + (module_ == M::Img ? "Width" : "Amount") + id;
            const float v = param(key);
            const float amount = module_ == M::Exc ? v / 15 : v;
            if (right > left)
            {
                const float y = r.centreY() - amount * r.h * .41f;
                paint::fill(c, {left, r.y, right - left, r.h}, paint::withAlpha(color, 14));
                paint::fill(c, {left, std::min(y, r.centreY()), right - left, std::abs(y - r.centreY())}, paint::withAlpha(color, 45));
                c.drawLine(left, y, right, y, pro::stroke(color, 2));
                c.drawLine(right, r.y, right, r.bottom(), pro::stroke(paint::withAlpha(color, 130), 1));
                pro::text(c, valueText(master_.find(key), v), {left, r.y + 5, right - left, 18}, color, 13, Align::Centre, true);
            }
            left = right;
        }
    }
}

void SonoraMasterFace::paintStatus(SkCanvas& c, Rect r)
{
    const bool working = assist_->active();
    const auto status = working || assist_->ready() || presetStatus_.empty() ? assist_->status() : presetStatus_;
    if (status.empty())
    {
        if (layoutMode() == Layout::Compact)
            pro::text(c, "SONORA MASTER     /     MAXIMIZER", r, muted, 11, Align::Centre, true);
        return;
    }
    if (working)
    {
        auto bar = r.removeFromBottom(4);
        pro::rounded(c, bar, 2, edge);
        pro::rounded(c, bar.removeFromLeft(bar.w * assist_->progress()), 2, kAccent);
    }
    pro::text(c, status, r, assist_->ready() ? kReduce : kAccent, 12, Align::Left, true);
}

void SonoraMasterFace::paintBack(SkCanvas& c, Layout layout)
{
    const auto d = designSize();
    c.drawRect(SkRect::MakeWH(d.w, d.h), gradient(0, d.h, 0xff111a27, 0xff090d13));
    if (layout == Layout::Compact)
    {
        paintStatus(c, {298, 6, 580, 32});
        c.drawLine(10, 42, 890, 42, pro::stroke(edge, 1));
        paintMeters(c, {747, 47, 143, 116}, true);
        return;
    }
    for (int i = 0; i < 7; ++i)
    {
        constexpr float height[]{6, 14, 24, 13, 31, 19, 8};
        const float h = height[i], x = 21 + 4.f * (float) i;
        c.drawLine(x, 29 - h * .5f, x, 29 + h * .5f, pro::stroke(kAccent, 2.5f));
    }
    pro::text(c, "sonora", {58, 11, 74, 32}, paper, 21, Align::Left, true);
    pro::text(c, "master", {135, 11, 90, 32}, kAccent, 21, Align::Left, true);
    pro::text(c, (version.empty() ? "Latency" : version) + format("    %.0f samples", (double) master_.latencySamples()), {938, 18, 222, 21}, muted, 11, Align::Right);
    paintStatus(c, {532, 11, 407, 34});
    paintDisplay(c, kDisplay);
    panel(c, kMeters);
    pro::text(c, "OUTPUT", {948, 157, 95, 18}, kAccent, 11, Align::Centre, true);
    pro::text(c, "REDUCTION", {1054, 157, 95, 18}, kReduce, 11, Align::Centre, true);
    for (int i = 0; i < 4; ++i)
    {
        const bool gr = i >= 2;
        const float x = 968 + 52.f * (float) i;
        const float level = gr ? (i == 2 ? dynamics_ : maximizer_) : 20 * std::log10(std::max(1.e-6f, spectrum_.levels()[(size_t) i]));
        const float v = std::clamp(gr ? level / 12 : 1 + level / 60, 0.f, 1.f);
        constexpr const char* labels[]{"L", "R", "DYN", "MAX"};
        pro::text(c, labels[i], {x - 24, 179, 48, 15}, muted, 10, Align::Centre, true);
        for (int j = 0; j < 40; ++j)
        {
            const float y = 198 + (float) (gr ? j : 39 - j) * 4;
            const auto col = gr ? kReduce : j >= 39 ? 0xffff8299 : j > 35 ? kReduce : kAccent;
            paint::fill(c, {x - 8, y, 16, 3}, (float) j < v * 40 ? col : paint::withAlpha(col, 34));
        }
        pro::text(c, level < -90 ? "−∞" : format("%.1f", std::abs(level) < .05f ? 0.f : gr ? -level : level), {x - 25, 365, 50, 20}, gr ? kReduce : kAccent, 12, Align::Centre, true);
    }
    for (int i = 0; i <= 4; ++i)
    {
        const float y = 191 + 39.5f * (float) i;
        pro::text(c, std::to_string(-15 * i), {981, y, 26, 13}, muted, 9);
        pro::text(c, std::to_string(-3 * i), {1085, y, 26, 13}, muted, 9);
    }
    if (module_ == M::Max)
    {
        panel(c, {16, 411, 336, 251});
        panel(c, {364, 411, 562, 251});
        panel(c, {938, 411, 226, 251});
        pro::sectionTitle(c, "LIMITING MODE", 32, 426, kAccent);
        if (builtMode_ >= 2 && builtMode_ <= 4)
            pro::sectionTitle(c, "STYLE", 32, 539, hues[1]);
        else
        {
            pro::sectionTitle(c, "GAIN REDUCTION", 32, 551, kReduce);
            pro::text(c, format("%.1f dB", maximizer_), {212, 546, 122, 23}, kReduce, 16, Align::Right, true);
            for (int i = 0; i < 48; ++i)
                paint::fillRounded(c, {32 + (float) i * 6.4f, 583, 4.5f, 20}, 1, (float) i < maximizer_ * 4 ? kReduce : edge);
            for (int i = 0; i <= 4; ++i)
                pro::text(c, std::to_string(3 * i), {18 + (float) i * 75, 610, 30, 16}, muted, 11, Align::Centre);
        }
        pro::sectionTitle(c, "LOUDNESS", 385, 426, kAccent);
        pro::sectionTitle(c, "PEAK CONTROL", 958, 426, kReduce);
        c.drawLine(696, 435, 696, 635, pro::stroke(edge, 1));
    }
    else
    {
        panel(c, {16, 411, 1148, 251});
        if (pages() == 1) pro::sectionTitle(c, kShort[module_], 34, 427, hues[module_]);
    }
}

void SonoraMasterFace::paintFront(SkCanvas& c, Layout layout)
{
    if (layout == Layout::Full) paintHelp(c, {20, 676, 1140, 18});
}
} // namespace sonora::ui
