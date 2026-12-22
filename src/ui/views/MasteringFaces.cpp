#include "ui/views/MasteringFaces.h"
#include "devices/native/MasterTransfer.h"
#include "engine/EngineGraph.h"
#include "ui/UiContext.h"
#include "devices/native/Mastering.h"
#include "dsp/DeviceSpectrum.h"
#include "ui/widgets/Buttons.h"
#include "ui/widgets/Knob.h"
#include <cmath>

namespace sonora::ui
{
namespace
{
// MAS-4. Use the 239 px UI-42 effect capture's side columns and display
// gutters. The processor-specific controls follow the same knob laws.
using Eq = devices::MasterEq;
using Bus = devices::MasterBus;
using Clip = devices::MasterClipper;
using Limit = devices::MasterLimiter;

class EqRack final : public ReferenceFace
{
public:
    EqRack(Eq* eq, Tag bind, std::function<void()> open)
        : ReferenceFace(eq, 598, 0, 0, std::move(bind)), eq_(eq)
    {
        controls_[0] = knob([this] { return index(Eq::Frequency); }, "Freq", 4, 7, 69, 70, Law::logarithmic(20, 20000));
        controls_[1] = knob([this] { return index(Eq::Gain); }, "Gain", 4, 86, 69, 158, Law::linear(-18, 18));
        controls_[2] = knob([this] { return index(Eq::Q); }, "Q", 4, 173, 69, 236, Law::logarithmic(.1f, 24));
        controls_[3] = chooser([this] { return index(Eq::Shape); }, 493, 69, 591, 91);
        controls_[4] = chooser([this] { return index(Eq::Channel); }, 493, 118, 591, 140);
        button("Open EQ", 493, 7, 591, 36, std::move(open))->tooltip = "Open this EQ in a separate window";
        auto* active = button("Active", 493, 158, 591, 181, [this] {
            eq_->setParameter(index(Eq::Enabled), enabled(band_) ? 0.f : 1.f);
        });
        active->isOn = [this] { return enabled(band_); };
        controls_[5] = active;
        bank_ = button("1–8", 493, 202, 591, 232, [this] { select((band_ + 8) % 24); });
        bank_->tooltip = "Next eight EQ bands";
        for (int i = 0; i < 8; ++i)
        {
            const float x = 73 + (float) i * 51.5f;
            bands_[i] = button("", x, 202, x + 48, 232, [this, i] {
                const int b = band_ / 8 * 8 + i;
                select(b);
                if (! enabled(b)) eq_->setParameter(index(Eq::Enabled), 1);
            });
            bands_[i]->isOn = [this, i] { return band_ % 8 == i; };
        }
        select(0);
        tooltip = "Drag a point to shape the EQ. Scroll for Q. Double-click empty space to add a band.";
    }
    Rect graphBounds() const override { return at(73, 4, 482, 195); }
    void tick() override
    {
        ReferenceFace::tick();
        if (display_.update(eq_->rackTap, 1. / 30)) repaint();
    }
    void paint(SkCanvas& c, const Theme& t) override
    {
        fillBody(c, t, false);
        label(c, t, "Filter", 493, 47, 591, 68);
        label(c, t, "Channel", 493, 96, 591, 117);
        const auto g = graphBounds();
        const auto ink = t.color("RetroDisplayScaleText"), curve = t.color("RangeDefault"), amber = t.color("ChosenDefault");
        const auto grid = paint::withAlpha(ink, 47);
        displayPanel(c, t, 73, 4, 482, 195);
        c.save();
        c.clipRect(g.sk());
        for (int j = -12; j <= 12; j += 6)
        {
            const float y = g.centreY() - g.h * (float) j / 36;
            paint::line(c, g.x, y, g.right(), y, grid);
            paint::text(c, std::to_string(j), {g.x + 2, y - 8, 24, 16}, ink, text() * .85f);
        }
        for (int f : {50, 100, 200, 500, 1000, 2000, 5000, 10000})
        {
            const float x = xpos((float) f);
            paint::line(c, x, g.y, x, g.bottom(), grid);
            if (f == 100 || f == 1000 || f == 10000)
                paint::text(c, f == 100 ? "100" : f == 1000 ? "1k" : "10k", {x + 2, g.bottom() - 15, 34, 14}, ink, text() * .85f);
        }
        const auto& bins = display_.curve();
        for (size_t i = 0; i < bins.size(); ++i)
        {
            const float x = xpos(dsp::SpectrumAnalyzer::curveFrequency((int) i));
            paint::line(c, x, g.bottom(), x, g.bottom() - g.h * std::clamp(1.f + bins[i] / 90.f, 0.f, 1.f),
                        paint::withAlpha(ink, 80), 1.5f);
        }
        const auto rate = std::max(8000., eq_->rackTap.sampleRate());
        std::array<Eq::Response, Eq::Bands> filters{};
        int count = 0;
        for (int b = 0; b < Eq::Bands; ++b)
            if (enabled(b) && (value(b, Eq::Channel) < .5f || std::abs(value(b, Eq::Channel) - value(band_, Eq::Channel)) < .5f))
                filters[(size_t) count++] = eq_->response(b, rate, eq_->dynamicGain(b));
        float last = 0;
        for (int i = 0; i <= 192; ++i)
        {
            const float frac = (float) i / 192, x = g.x + frac * g.w;
            const float hz = 20 * std::pow(1000.f, frac);
            double mag = 1;
            for (int k = 0; k < count; ++k) mag *= filters[(size_t) k].magnitudeAt(hz, rate);
            const float y = g.centreY() - g.h * (float) std::log10(std::max(mag, 1.e-8)) * 20 / 36;
            if (i) paint::line(c, x - g.w / 192, last, x, y, curve, 1.5f);
            last = y;
        }
        for (int b = 0; b < Eq::Bands; ++b)
            if (enabled(b))
            {
                const auto point = handle(b);
                paint::fillRounded(c, point, point.h / 2, b == band_ ? amber : curve);
                paint::text(c, std::to_string(b + 1), point, SK_ColorBLACK, text() * .85f, Align::Centre, true);
            }
        c.restore();
    }
    void mouseDown(const MouseEvent& e) override
    {
        dragging_ = false;
        if (e.right) return;
        for (int b = Eq::Bands - 1; b >= 0; --b)
            if (enabled(b) && handle(b).contains(e.x, e.y)) { select(b); dragging_ = true; break; }
    }
    void mouseUp(const MouseEvent&) override { dragging_ = false; }
    void mouseDrag(const MouseEvent& e) override
    {
        if (! dragging_) return;
        const auto g = graphBounds();
        eq_->setParameter(index(Eq::Frequency), 20 * std::pow(1000.f, std::clamp((e.x - g.x) / g.w, 0.f, 1.f)));
        if (Eq::hasGain((int) std::lround(value(band_, Eq::Shape)))) eq_->setParameter(index(Eq::Gain), (g.centreY() - e.y) * 36 / g.h);
        repaint();
    }
    void mouseDoubleClick(const MouseEvent& e) override
    {
        if (! graphBounds().contains(e.x, e.y)) return;
        for (int b = Eq::Bands - 1; b >= 0; --b)
            if (enabled(b) && handle(b).contains(e.x, e.y)) { select(b); repaint(); return; }
        for (int i = 0; i < Eq::Bands; ++i)
            if (! enabled(i))
            {
                select(i);
                eq_->setParameter(index(Eq::Shape), 0);
                eq_->setParameter(index(Eq::Enabled), 1);
                dragging_ = true;
                mouseDrag(e);
                dragging_ = false;
                break;
            }
    }
    bool mouseWheel(const MouseEvent& e) override
    {
        if (! graphBounds().contains(e.x, e.y)) return false;
        eq_->setParameter(index(Eq::Q), value(band_, Eq::Q) * (e.wheelDeltaY > 0 ? 1.1f : 1 / 1.1f));
        repaint();
        return true;
    }
private:
    int index(int p) const { return band_ * Eq::Stride + p; }
    float value(int b, int p) const { return eq_->getParameter(b * Eq::Stride + p); }
    bool enabled(int b) const { return value(b, Eq::Enabled) > .5f; }
    float xpos(float hz) const { auto g = graphBounds(); return g.x + g.w * std::log10(hz / 20) / 3; }
    Rect handle(int b) const
    {
        const auto g = graphBounds();
        const float gain = Eq::hasGain((int) std::lround(value(b, Eq::Shape))) ? value(b, Eq::Gain) : 0.f;
        const float r = unit() * 10;
        return {std::clamp(xpos(value(b, Eq::Frequency)), g.x + r, g.right() - r) - r,
                std::clamp(g.centreY() - gain * g.h / 36, g.y + r, g.bottom() - r) - r, 2 * r, 2 * r};
    }
    void select(int b)
    {
        band_ = b;
        const int start = b / 8 * 8;
        bank_->setLabel(std::to_string(start + 1) + "–" + std::to_string(start + 8) + "  ▸");
        for (int i = 0; i < 8; ++i) bands_[i]->setLabel(std::to_string(start + i + 1));
        constexpr int ids[]{Eq::Frequency, Eq::Gain, Eq::Q, Eq::Shape, Eq::Channel, Eq::Enabled};
        for (int i = 0; i < 6; ++i) tag(controls_[i], index(ids[i]));
        repaint();
    }
    Eq* eq_;
    int band_ = 0;
    bool dragging_ = false;
    Widget* controls_[6]{};
    TextButton* bank_ = nullptr;
    TextButton* bands_[8]{};
    dsp::DeviceSpectrum display_;
};

class DynamicsRack final : public ReferenceFace
{
public:
    enum Kind { Glue, Shave, LimitPeaks };
    DynamicsRack(devices::DeviceProcessor* processor, Tag bind, Kind kind, std::atomic<float>& reduction)
        : ReferenceFace(processor, kind == Glue ? 485 : 397, 0, 0, std::move(bind)), kind_(kind), reduction_(reduction)
    {
        auto control = [this](int i, std::string name, int row, bool right, bool log = false) {
            const auto& p = processor_->parameters()[(size_t) i];
            const bool tone = kind_ == Glue && i >= Bus::Presence;
            const float x = tone ? 397.f : right ? 309.f : 4.f, y = 6.f + (tone ? 58.f : 78.f) * (float) row;
            knob(i, name, x, y, x + 84, y + (tone ? 55.f : 69.f), log ? Law::logarithmic(p.minValue, p.maxValue) : Law::linear(p.minValue, p.maxValue));
        };
        if (kind == Glue)
        {
            control(Bus::Ratio, "Ratio", 0, false);
            control(Bus::Attack, "Attack", 1, false, true);
            control(Bus::Release, "Release", 2, false, true);
            control(Bus::Threshold, "Threshold", 0, true);
            control(Bus::Width, "Width", 1, true);
            control(Bus::MonoHz, "Mono bass", 2, true);
            control(Bus::Presence, "Presence", 0, true);
            control(Bus::Air, "Air", 1, true);
            control(Bus::Detail, "Detail", 2, true);
            control(Bus::Punch, "Punch", 3, true);
        }
        else
        {
            control(0, "Drive", 0, false);
            control(1, "Ceiling", 1, false);
            control(2, kind == Shave ? "Knee" : "Release", 2, false, kind == LimitPeaks);
            if (kind == Shave)
            {
                chooser(Clip::Curve, 310, 34, 390, 59);
                control(Clip::Mix, "Mix", 1, true);
                control(Clip::Trim, "Trim", 2, true);
            }
            else
            {
                control(Limit::Lookahead, "Lookahead", 0, true, true);
                toggle(Limit::Adaptive, "Auto", 311, 111, 389, 136);
                toggle(Limit::TruePeak, "4× TP", 311, 190, 389, 215);
            }
        }
    }
    Rect graphBounds() const override { return at(91, 5, 306, 234); }
    void tick() override
    {
        ReferenceFace::tick();
        const float now = processor_->isBypassed() ? 0.f : reduction_.load();
        if (now > 0 || remaining_ > 0)
        {
            std::move(history_.begin() + 1, history_.end(), history_.begin());
            history_.back() = now;
            remaining_ = now > 0 ? (int) history_.size() : remaining_ - 1;
            repaint();
        }
    }
    void paint(SkCanvas& c, const Theme& t) override
    {
        fillBody(c, t, false);
        displayPanel(c, t, 91, 5, 306, 234);
        if (kind_ == Shave) label(c, t, "Curve", 310, 8, 390, 32);
        if (kind_ == LimitPeaks)
        {
            label(c, t, "Release", 310, 85, 390, 109);
            label(c, t, "Detector", 310, 164, 390, 188);
        }
        const auto fg = t.color("RetroDisplayScaleText"), grid = paint::withAlpha(fg, 46);
        const auto cyan = t.color("RangeDefault"), amber = t.color("ChosenDefault");
        label(c, t, kind_ == Glue ? "Compression" : kind_ == Shave ? "Clipper   4×" : "Limiter", 99, 10, 298, 32, Align::Left, true, fg);
        const auto g = at(102, 39, 294, 151);
        for (int j = 0; j <= 4; ++j)
        {
            const float x = g.x + g.w * (float) j * .25f, y = g.y + g.h * (float) j * .25f;
            paint::line(c, g.x, y, g.right(), y, grid);
            paint::line(c, x, g.y, x, g.bottom(), grid);
        }
        const auto p = [this](int j) { return processor_->getParameter(j); };
        paint::line(c, g.x, g.bottom(), g.right(), g.y, paint::withAlpha(fg, 100));
        float previous = g.bottom();
        const float ceiling = dsp::dbToGain(p(1));
        for (int i = 0; i <= 120; ++i)
        {
            const float fraction = (float) i / 120, input = -36 + 42 * fraction;
            float output = input;
            if (kind_ == Glue) output = std::min(input, p(0) + (input - p(0)) / p(1));
            else if (kind_ == LimitPeaks) output = std::min(input + p(0), p(1));
            else
            {
                const float dry = dsp::dbToGain(input);
                const float wet = devices::clipMagnitude(dsp::dbToGain(input + p(0)), ceiling, p(2) * .01f * ceiling, p(3) > .5f);
                output = dsp::gainToDb(std::lerp(dry, wet, p(4) * .01f)) + p(5);
            }
            const float x = g.x + fraction * g.w, y = g.bottom() - g.h * std::clamp((output + 36) / 42, 0.f, 1.f);
            if (i) paint::line(c, x - g.w / 120, previous, x, y, cyan, 1.6f);
            previous = y;
        }
        const float threshold = kind_ == Glue ? p(0) : p(1) - p(0);
        const float x = g.x + g.w * std::clamp((threshold + 36) / 42, 0.f, 1.f);
        paint::line(c, x, g.y, x, g.bottom(), amber);
        const auto h = at(102, 164, 294, 199);
        paint::line(c, h.x, h.y, h.right(), h.y, grid);
        for (size_t i = 0; i < history_.size(); ++i)
        {
            const float u = h.x + h.w * (float) i / (float) history_.size();
            paint::line(c, u, h.y, u, h.y + h.h * std::min(1.f, history_[i] / 12), amber, 2 * unit());
        }
        label(c, t, "Reduction", 102, 203, 214, 230, Align::Left, false, fg);
        label(c, t, significant(history_.back()) + " dB", 206, 203, 294, 230, Align::Right, true, amber);
    }
private:
    Kind kind_;
    std::atomic<float>& reduction_;
    std::array<float, 96> history_{};
    int remaining_ = 0;
};

class ToneRack final : public ReferenceFace
{
public:
    ToneRack(devices::ToneGroup* tone, Tag bind) : ReferenceFace(tone, 742, 0, 0, std::move(bind))
    {
        constexpr const char* broad[]{"Low", "Mid", "High"};
        constexpr const char* centres[]{"160 Hz", "1 kHz", "4 kHz"};
        for (int i = 0; i < model::toneBands; ++i)
        {
            const int point = i - model::broadBands;
            const float x = 7 + (float) i * 66 + (point >= 0 ? 8 : 0);
            toggle(i * 2, point < 0 ? broad[i] : std::to_string(point + 1), x, 124, x + 60, 148);
            const auto hz = point < 0 ? centres[i] : std::string(model::masterLabels[(size_t) point]) + (point < 4 ? " Hz" : "");
            knob(i * 2 + 1, hz, x, 156, x + 60, 234, Law::linear(-9, 9))->marker = .5f;
        }
    }
    Rect graphBounds() const override { return at(7, 6, 735, 117); }
    void paint(SkCanvas& c, const Theme& t) override
    {
        fillBody(c, t, false);
        displayPanel(c, t, 7, 6, 735, 117);
        const auto g = graphBounds();
        const auto ink = t.color("RetroDisplayScaleText"), selected = t.color("ChosenDefault");
        const auto grid = paint::withAlpha(ink, 58);
        for (int db : {-6, 0, 6})
        {
            const float y = g.centreY() - g.h * (float) db / 24;
            paint::line(c, g.x, y, g.right(), y, grid);
            paint::text(c, std::to_string(db), {g.x + 3, y - 7, 24, 14}, ink, text() * .84f);
        }
        for (size_t j = 0; j < model::masterCentres.size(); ++j)
        {
            const bool linked = processor_->getParameter(2 * (model::broadBands + (int) j)) > .5f;
            const float x = g.x + g.w * std::log10(model::masterCentres[j] / 20.f) / 3.f;
            paint::line(c, x, g.y, x, g.bottom(), linked ? paint::withAlpha(selected, 158) : grid);
            paint::text(c, model::masterLabels[j], {x - 19, g.bottom() - 15, 38, 14}, linked ? selected : ink,
                        text() * .84f, Align::Centre, linked);
        }
        using Filter = devices::BiquadCoeffs;
        const auto rate = ctx().graph ? ctx().graph->preparedSampleRate : 48000.;
        std::array<Filter, model::toneBands> filters{};
        int active = 0;
        for (int i = 0; i < model::toneBands; ++i)
            if (processor_->getParameter(2 * i) > .5f)
                filters[(size_t) active++] = devices::ToneGroup::filter(i, rate, processor_->getParameter(2 * i + 1));
        float last = 0;
        for (int i = 0; i <= 128; ++i)
        {
            const float a = (float) i / 128, x = g.x + g.w * a;
            double mag = 1;
            const double hz = 20 * std::pow(1000., a);
            for (int j = 0; j < active; ++j) mag *= filters[(size_t) j].magnitudeAt(hz, rate);
            const float y = g.centreY() - g.h * std::clamp((float) std::log10(mag) * 20 / 24, -.5f, .5f);
            if (i) paint::line(c, x - g.w / 128, last, x, y, t.color("RangeDefault"), 1.5f);
            last = y;
        }
    }
};
} // namespace

ReferenceFace* addMasteringFace(Widget& parent, devices::DeviceProcessor* processor, ReferenceFace::Tag bind, std::function<void()> open)
{
    if (auto* eq = dynamic_cast<Eq*>(processor)) return parent.add<EqRack>(eq, bind, std::move(open));
    if (auto* d = dynamic_cast<Bus*>(processor)) return parent.add<DynamicsRack>(d, bind, DynamicsRack::Glue, d->reduction);
    if (auto* d = dynamic_cast<Clip*>(processor)) return parent.add<DynamicsRack>(d, bind, DynamicsRack::Shave, d->reduction);
    if (auto* d = dynamic_cast<Limit*>(processor)) return parent.add<DynamicsRack>(d, bind, DynamicsRack::LimitPeaks, d->reduction);
    if (auto* d = dynamic_cast<devices::ToneGroup*>(processor)) return parent.add<ToneRack>(d, bind);
    return nullptr;
}
} // namespace sonora::ui
