#include "ui/views/DetailView.h"

#include "ui/WheelScale.h"
#include "ui/DeviceMenu.h"

#include "ui/views/PianoRoll.h"
#include "ui/views/MpeEditor.h"
#include "ui/views/ClipControls.h"
#include "ui/views/MonitorPanel.h"
#include "ui/views/ClipEnvelopeEditor.h"
#include "ui/views/SampleView.h"
#include "ui/views/NativeEditors.h"
#include "ui/views/DeviceFace.h"
#include "ui/views/SamplerFace.h"
#include "ui/views/MasteringFaces.h"
#include "ui/views/ReferenceFace.h"
#include "ui/views/RackFace.h"
#include "ui/views/ResynthEditor.h"

#include "core/DeviceCatalog.h"
#include "core/Edit.h"
#include "devices/native/Reverb.h"
#include "ui/views/EffectPanels.h"
#include "ui/views/PluginPanel.h"
#include "devices/RackProcessor.h"
#include "devices/native/Simpler.h"
#include "devices/native/LfoShaper.h"
#include "devices/native/CurveLfo.h"
#include "devices/native/WavetableSynth.h"
#include "devices/native/Delay.h"
#include "ui/views/CurveLfoEditor.h"
#include "ui/views/KickstractFace.h"
#include "ui/views/ProFaceWindow.h"
#include "ui/views/SidechainPanel.h"
#include "ui/views/HushFace.h"
#include "devices/native/HushSession.h"
#include "ui/views/WavetableEditor.h"
#include "ui/views/WavetableMiniView.h"
#include "engine/EngineGraph.h"
#include "plugins/PluginDevice.h"
#include "ui/Controls.h"
#include "ui/MeterBallistics.h"
#include "ui/Painter.h"
#include "ui/UiContext.h"
#include "ui/MixGain.h"
#include "ui/widgets/Buttons.h"
#include "ui/widgets/Fader.h"
#include "ui/widgets/Knob.h"
#include "ui/widgets/Splitter.h"

#include "include/core/SkPaint.h"
#include "include/core/SkPathBuilder.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace sonora::ui
{
bool DetailView::browserDrop(const BrowserDrag& payload, const MouseEvent& e)
{
    if (payload.kind == BrowserDrag::Kind::Sample) return false;
    auto placed = payload;
    if (takesChainDrop(payload)) placed.chainPosition = chainGapAt(e.x); // UI-84: where it was let go, not the chain's end
    if (ctx().dropBrowserItem) ctx().dropBrowserItem(placed, ctx().selectedTrack, 0, -1);
    return true;
}

namespace
{
using devices::DeviceProcessor;

constexpr float kTitle = 18.0f, kDeviceGap = 8.0f, kChainStart = 8.0f;
// UI-42: every device title ends with the reference's hot-swap / save / menu circles (measured 17.5 capture px across,
// centres 58 / 35 / 13 px from the device's right edge at 0.703 units per capture px). Title widgets stay left of them.
constexpr float kTitleIcons = 50.0f, kTitleIconSize = 12.3f;
constexpr float kTitleIconRight[3] = {40.8f, 24.6f, 9.1f};

// Simpler's Sample / Controls title tabs: flat boxes, the selected one lighter (reference look).
class SimplerTab final : public TextButton
{
public:
    explicit SimplerTab(std::string label) : TextButton(std::move(label), Style::Plain) {}
    void paint(SkCanvas& c, const Theme& t) override
    {
        const bool on = isOn && isOn();
        paint::fill(c, localBounds().reduced(0, 1), on ? t.color("ControlBackground") : paint::withAlpha(t.color("ControlContrastFrame"), 40));
        paint::text(c, label(), localBounds(), t.color("ControlForeground"), t.metrics.smallFontSize, Align::Centre);
    }
};

std::string fmt(const char* f, double v)
{
    char buf[32];
    std::snprintf(buf, sizeof(buf), f, v);
    return buf;
}

Knob::Source paramSource(DeviceProcessor* dev, int index)
{
    const auto& info = dev->parameters()[(size_t) index];
    Knob::Source s;
    s.get = [dev, index] { return dev->getParameter(index); };
    const bool discrete = ! info.choices.empty();
    if (auto* delay = dynamic_cast<devices::Delay*>(dev))
        s.set = [delay, index, discrete](float v) { delay->setParameterLinked(index, discrete ? std::round(v) : v); };
    else
        s.set = [dev, index, discrete](float v) { dev->setParameter(index, discrete ? std::round(v) : v); };
    s.minValue = info.minValue;
    s.maxValue = info.maxValue;
    s.defaultValue = info.defaultValue;
    s.bipolar = info.minValue < 0 && info.maxValue > 0;
    s.logarithmic = info.unit == "Hz" && info.minValue > 0;
    const auto unit = info.unit;
    const auto choices = info.choices;
    s.format = [unit, choices](float v) {
        if (! choices.empty())
            return choices[(size_t) std::clamp((int) std::lround(v), 0, (int) choices.size() - 1)];
        if (unit == "Hz")
            return v >= 1000 ? fmt("%.2f kHz", v / 1000.0) : v < 10 ? fmt("%.2f Hz", v) : fmt("%.0f Hz", v);
        if (unit == "ms")
            return v >= 1000 ? fmt("%.2f s", v / 1000.0) : v < 10 ? fmt("%.2f ms", v) : fmt("%.1f ms", v);
        if (unit == "s")
            return fmt("%.2f s", v);
        if (unit == "pct")
            return fmt("%.0f %%", v);
        if (unit == "int")
            return fmt("%.0f", v);
        if (unit == "note")
            return fmt("1/%g", v);
        if (unit == "dB")
            return fmt("%.1f dB", v);
        if (unit == "%")
            return fmt("%.0f %%", v * 100.0);
        if (unit == "lin")
            return v <= 0.000317f ? std::string("-inf dB") : fmt("%.1f dB", 20.0 * std::log10(v));
        return fmt("%.2f", v);
    };
    return s;
}

// ---------------------------------------------------------------- device box
// UI-66: the rack's Rand (pill) and Map (square) title buttons, as the reference draws them.
class RackTitleButton final : public TextButton
{
public:
    RackTitleButton(std::string label, bool pill) : TextButton(std::move(label), Style::Plain), pill_(pill) {}
    void paint(SkCanvas& c, const Theme& t) override
    {
        const auto r = localBounds();
        const bool on = isOn && isOn();
        const float radius = pill_ ? r.h * 0.5f : 0.0f;
        paint::fillRounded(c, r, radius, t.color("ControlContrastFrame"));
        paint::fillRounded(c, r.reduced(1.2f, 1.2f), std::max(0.0f, radius - 1.2f),
                           on ? t.color("MacroAssignment") : t.color("ControlBackground"));
        paint::text(c, label(), r, t.color("ControlForeground"), r.h * 0.78f, Align::Centre);
    }
private:
    bool pill_;
};

// UI-66: over a rack chain's device while its rack is in Map mode: mappable controls are tinted, the ones following a
// macro labelled, and a click maps the control under the pointer to the chosen macro (right click removes the mapping).
class MacroMapOverlay final : public Widget
{
public:
    struct Target { Widget* widget; int parameter; };
    std::function<const std::vector<Target>&()> targets;
    std::function<int(int)> mappedMacro; // parameter -> macro index or -1
    std::function<void(int parameter, bool remove)> map;
    void paint(SkCanvas& c, const Theme& t) override
    {
        const auto assign = t.color("MacroAssignment");
        const auto origin = boundsInRoot();
        for (const auto& target : targets())
        {
            if (! Widget::isAlive(target.widget) || ! shown(target.widget)) continue;
            const auto b = target.widget->boundsInRoot();
            const Rect r{b.x - origin.x, b.y - origin.y, b.w, b.h};
            const int macro = mappedMacro(target.parameter);
            paint::fill(c, r, paint::withAlpha(assign, macro >= 0 ? 150 : 70));
            if (macro >= 0)
            {
                paint::stroke(c, r, macro == ctx().rackMacroToMap ? t.color("ControlForeground") : assign, 1.5f);
                paint::text(c, "M" + std::to_string(macro + 1), r.withHeight(std::min(r.h, 12.0f)), t.color("ControlForeground"),
                            t.metrics.smallFontSize, Align::Right);
            }
        }
    }
    void mouseDown(const MouseEvent& e) override
    {
        const auto origin = boundsInRoot();
        for (const auto& target : targets())
        {
            if (! Widget::isAlive(target.widget) || ! shown(target.widget)) continue;
            if (target.widget->boundsInRoot().contains(e.x + origin.x, e.y + origin.y)) { map(target.parameter, e.right); return; }
        }
    }
private:
    static bool shown(const Widget* w)
    {
        for (; w != nullptr; w = w->parent()) if (! w->visible) return false;
        return true;
    }
};

// MAS-21. Keep the measured Utility face intact. Only Mix Check inserts get the adjacent readout.
class MixGainPanel final : public Widget
{
public:
    static constexpr float panelWidth = 132;
    MixGainPanel(int track, int slot) : track_(track), slot_(slot)
    {
        tooltip = "The target is the programmed adjustment. The Gain knob follows the current playhead.";
        play_ = add<TextButton>("", TextButton::Style::Plain);
        play_->onClick = [this] { mixGain(ctx(), track_, slot_).audition(ctx(), track_); };
    }

    void layout() override
    {
        play_->setBounds({9, height() - 26, width() - 18, 20});
    }

    void tick() override
    {
        const auto action = mixGain(ctx(), track_, slot_).action();
        play_->visible = ! action.empty();
        play_->setLabel(action);
        repaint();
    }

    void paint(SkCanvas& c, const Theme& t) override
    {
        const auto g = mixGain(ctx(), track_, slot_);
        const auto state = g.status();
        const auto ink = t.color("ControlForeground");
        const auto back = t.color("ControlContrastFrame");
        auto r = localBounds();
        paint::fillRounded(c, r, 4, paint::withAlpha(back, 50));
        r = r.reduced(6, 4);
        if (! g.action().empty()) r.removeFromBottom(24);
        const bool tall = r.h >= 104;
        const auto label = g.trim ? "TRACK GAIN" : g.duck ? "DUCK DEPTH" : "LOCAL GAIN";
        paint::text(c, label, r.removeFromTop(tall ? 18 : 13), ink, 10, Align::Centre, true);
        paint::text(c, g.envelope || g.trim ? MixGain::db(g.target) : "—", r.removeFromTop(tall ? 27 : 19),
                    ink, tall ? 18 : 14, Align::Centre, true);
        paint::text(c, g.scope(), r.removeFromTop(17), ink, 11, Align::Centre, true);
        const auto beat = ctx().transport ? ctx().transport->positionBeats() : -1.;
        const bool outside = g.envelope && ! g.duck && ! g.trim &&
            (beat < g.envelope->points.front().time || beat >= g.envelope->points.back().time);
        const auto now = ! state.empty() ? state : outside && std::abs(g.current - 1.f) < .001f ?
            "Outside passage" : "Now  " + MixGain::db(g.current);
        auto live = r.removeFromBottom(19);
        paint::fillRounded(c, live, 3, state.empty() ? t.color("ControlBackground") : t.color("ChosenDefault"));
        paint::text(c, now, live, ink, 10.5f, Align::Centre, true);
        if (r.h < 18 || ! g.envelope) return;
        const auto& points = g.envelope->points;
        const double start = points.front().time;
        const double span = points.back().time - start;
        if (span <= 0) return;
        const auto line = r.reduced(3, 5);
        const auto x = [&](double time) { return line.x + line.w * (float) ((time - start) / span); };
        const auto y = [&](double value) {
            const float level = (float) (value - 1.) / std::max(.001f, std::abs(g.target - 1.f));
            return line.centreY() - line.h * .47f * std::clamp(level, -1.f, 1.f);
        };
        paint::line(c, line.x, line.centreY(), line.right(), line.centreY(), paint::withAlpha(ink, 70));
        for (size_t i = 1; i < points.size(); ++i)
            paint::line(c, x(points[i - 1].time), y(points[i - 1].value), x(points[i].time), y(points[i].value),
                        t.color("AutomationColor"), 1.5f);
        if (beat >= start && beat <= points.back().time)
            paint::line(c, x(beat), line.y, x(beat), line.bottom(), ink, 1.5f);
    }

private:
    int track_, slot_;
    TextButton* play_ = nullptr;
};

class DeviceBox : public Widget
{
public:
    // `compact` (UI-83): a Sonora Prism floats its dashboard and the chain shows its mini view; a Sonora Curve LFO shows
    // only its graph. The chain rebuilds the box when the choice changes (UiContext::wavetablePlacementRevision).
    DeviceBox(const model::Device& model, DeviceProcessor* proc, int trackIndex, int deviceIndex, int chain = -1, int child = -1,
              bool compact = false)
        : model_(model), proc_(proc), trackIndex_(trackIndex), deviceIndex_(deviceIndex), chain_(chain), child_(child)
    {
        // PLG-22: the reference's Sidechain section, folded by a small arrow, for every top-level device that listens to
        // another track and has no sidechain section of its own (plug-ins with a sidechain input, Hush, Phase Align).
        // A folded monitor keeps the route and the title's Sidechain menu, without the wide input panel.
        if (! compact && proc_ != nullptr && chain_ < 0 && proc_->takesSidechain() && model_.type != "Compressor2"
            && model_.type != "GlueCompressor" && model_.type != "Gate")
        {
            sidechainPanel_ = add<SidechainPanel>(proc_, trackIndex, deviceIndex);
            sidechainArrow_ = add<TextButton>("", TextButton::Style::Plain);
            sidechainArrow_->tooltip = "Show or hide the Sidechain section";
            sidechainArrow_->onClick = [this] {
                auto& closed = ctx().sidechainPanelsClosed;
                if (! closed.erase(model_.id)) closed.insert(model_.id);
                if (parent_) parent_->layout();
                repaint();
            };
        }
        if (model_.plugin)
        {
            pluginPanel_ = add<PluginPanel>(proc_, trackIndex, model.id, deviceIndex, chain);
            editorButton_ = add<IconButton>(IconButton::Icon::Wrench);
            editorButton_->flat = true; // in the second title ring, like the fold triangle in the first
            editorButton_->isEnabled = [this] { return proc_ && proc_->hasEditor(); };
            editorButton_->onClick = [this] {
                if (ctx().openPluginEditor) ctx().openPluginEditor(trackIndex_, deviceIndex_);
            };
        }
        if (proc_ == nullptr)
            return;

        onButton_ = add<TextButton>("", TextButton::Style::Toggle);
        onButton_->roundStyle = true;
        onButton_->midiTarget = midi::ControlTarget{midi::ControlTarget::Kind::DeviceOn, trackIndex_, deviceIndex_, 0, {}};
        onButton_->isOn = [this] { return ! proc_->isBypassed(); };
        onButton_->onClick = [this] {
            const bool on = proc_->isBypassed();
            proc_->setBypassed(! on);
            if (on && chain_ < 0 && ctx().reEnableDevice) ctx().reEnableDevice(trackIndex_, deviceIndex_); // UI-118
        };
        if (chain_ >= 0) onButton_->midiTarget.reset();
        if ((referenceFace_ = addMasteringFace(*this, proc_, [this](Widget* widget, int parameter) { tag(widget, parameter); },
                                                [this] { openProFaceWindow(); })))
            return;
        // COL-4c: a built-in stand-in for a missing Sonora VST3 keeps the plug-in's knob panel (same parameter order as
        // the VST3); the native editors would edit the plug-in's model as if it were the built-in device.
        if (model_.plugin && ! dynamic_cast<plugins::PluginDevice*>(proc_)) return;
        if (auto* rack = dynamic_cast<devices::RackProcessor*>(proc_)) // UI-66: macros, chain list, zone editors
        {
            rackFace_ = add<RackFace>(model, rack, trackIndex, deviceIndex, chain, child, [this](Widget* widget, int parameter) { tag(widget, parameter); });
            referenceFace_ = rackFace_;
            randButton_ = add<RackTitleButton>("Rand", true);
            randButton_->tooltip = "Randomize the macros";
            randButton_->onClick = [this] { rackFace_->randomizeMacros(); };
            mapButton_ = add<RackTitleButton>("Map", false);
            mapButton_->tooltip = "Map macros to parameters in the chains";
            mapButton_->isOn = [this] { return rackFace_->mapping(); };
            mapButton_->onClick = [this] { rackFace_->toggleMapping(); };
            return;
        }
        if (auto* synth = dynamic_cast<devices::Resynth*>(proc_))
        {
            resynth_ = add<ResynthEditor>(synth, trackIndex, deviceIndex, chain, child,
                                         [this](Widget* widget, int parameter) { tag(widget, parameter); });
            return;
        }
        // DEV-14b: the Sampler's face edits its layers and view settings in the model, so it knows where the device sits.
        if ((referenceFace_ = addSamplerFace(*this, model, proc_, {trackIndex, deviceIndex, chain, child},
                                             [this](Widget* widget, int parameter) { tag(widget, parameter); })))
            return;
        if ((referenceFace_ = addReferenceFace(*this, model, proc_, [this](Widget* widget, int parameter) { tag(widget, parameter); })))
            return;
        if (auto* lfo = dynamic_cast<devices::CurveLfo*>(proc_))
        {
            // UI-83: the title arrow folds the face to its live graph and back.
            if (compact)
            {
                curveLfoMini_ = add<CurveLfoMini>(lfo);
                curveLfoMini_->onClick = [this] { setChainMinimized(false); };
            }
            else curveLfo_ = add<CurveLfoEditor>(lfo, [this](Widget* widget, int parameter) { tag(widget, parameter); });
            foldButton_ = add<IconButton>(compact ? IconButton::Icon::FoldClosed : IconButton::Icon::FoldOpen);
            foldButton_->tooltip = compact ? "Show the whole device" : "Show only the graph";
            foldButton_->onClick = [this, compact] { setChainMinimized(! compact); };
            return;
        }
        if (auto* pro = addProFace(*this, proc_, compact)) // PLG-23: Stutter, Sweep, Phase Align, Kickstract... (scaled to the chain like Hush)
        {
            proFace_ = pro;
            if (model_.type == "SonoraPhaseAlign")
            {
                foldButton_ = add<IconButton>(compact ? IconButton::Icon::FoldClosed : IconButton::Icon::FoldOpen);
                foldButton_->tooltip = compact ? "Show Phase Align controls" : "Show only the phase monitor";
                foldButton_->onClick = [this, compact] { setChainMinimized(! compact); };
            }
            if (chain_ < 0) wireProFace(*pro, [this] { return &ctx(); }, trackIndex_, deviceIndex_);
            proFace_->onOpenWindow = [this] { openProFaceWindow(); };
            if (auto* kick = dynamic_cast<KickstractFace*>(pro)) // PLG-17e/f: Kickstract's timeline window, in racks too
                kick->onOpenTimeline = [this] { // the context is read on click: this panel is not attached yet
                    auto& x = ctx();
                    if (const auto key = x.wavetableKey(trackIndex_, deviceIndex_, chain_, child_); key && x.openKickstractTimeline)
                        x.openKickstractTimeline(*key);
                };
            proWindow_ = add<IconButton>(IconButton::Icon::FloatWindow);
            proWindow_->tooltip = "Open the editor in its own window";
            proWindow_->onClick = [this] { openProFaceWindow(); };
            return;
        }
        if (auto* hush = dynamic_cast<devices::HushDevice*>(proc_))
        {
            // PLG-14g: the VST3's face, scaled to the chain's height; the title icon (and Size > Open in a window) floats it.
            hush_ = add<HushFace>(hush->session());
            hush_->menuHost = []() -> juce::Component* { return juce::TopLevelWindow::getActiveTopLevelWindow(); };
            hush_->mappingTarget = [this](int parameter) -> std::optional<midi::ControlTarget> {
                if (chain_ >= 0) return std::nullopt;
                return midi::ControlTarget{midi::ControlTarget::Kind::DeviceParameter, trackIndex_, deviceIndex_, 0,
                                           proc_->parameters()[(size_t) parameter].id};
            };
            hush_->onOpenWindow = [this] { openHushWindow(); };
            hush_->onSidechainToggle = [this] { return chooseSidechainIfUnrouted(); };
            hushWindow_ = add<IconButton>(IconButton::Icon::FloatWindow);
            hushWindow_->onClick = [this] { openHushWindow(); };
            return;
        }
        if (DeviceFace::supports(proc_))
        {
            deviceFace_ = add<DeviceFace>(model, proc_, trackIndex, deviceIndex, chain, child,
                                         [this](Widget* widget, int parameter) { tag(widget, parameter); });
            if (chain < 0 && engine::mixUtility(model))
                mixPanel_ = add<MixGainPanel>(trackIndex, deviceIndex);
            if (deviceFace_->kind() == DeviceFace::Kind::Simpler)
                for (int page = 0; page < 2; ++page)
                {
                    auto* button = add<SimplerTab>(page == 0 ? "Sample" : "Controls");
                    button->isOn = [this, page] { return deviceFace_->selectedPage() == page; };
                    button->onClick = [this, page] { deviceFace_->selectPage(page); repaint(); };
                    sampleTabs_.push_back(button);
                }
            return;
        }
        if (auto* lfo = dynamic_cast<devices::LfoShaper*>(proc_)) lfoCurve_ = add<LfoCurveEditor>(lfo);
        if (auto* synth = dynamic_cast<devices::WavetableSynth*>(proc_))
        {
            // UI-27 / UI-83: the dashboard floats in its own window unless this instance was docked; the chain then shows
            // the mini view. The title arrow docks the full dashboard (or folds it back); the window icon opens the window.
            if (compact)
            {
                wavetableMini_ = add<WavetableMiniView>(synth);
                wavetableMini_->onClick = [this] { showWavetableWindow(); };
                foldButton_ = add<IconButton>(IconButton::Icon::FoldClosed);
                foldButton_->tooltip = "Show the whole device in the chain";
                foldButton_->onClick = [this] { placeWavetable(false); };
                wavetableOpen_ = add<IconButton>(IconButton::Icon::FloatWindow);
                wavetableOpen_->tooltip = "Open the editor in its own window";
                wavetableOpen_->onClick = [this] { showWavetableWindow(); };
                return;
            }
            wavetable_ = add<WavetableEditor>(synth, trackIndex, deviceIndex, chain, child);
            foldButton_ = add<IconButton>(IconButton::Icon::FoldOpen);
            foldButton_->tooltip = "Show the compact view";
            foldButton_->onClick = [this] { placeWavetable(true, false); };
            wavetableFloat_ = add<IconButton>(IconButton::Icon::FloatWindow);
            wavetableFloat_->tooltip = "Open the editor in its own window";
            wavetableFloat_->onClick = [this] { placeWavetable(true); };
            return;
        }

        if (const auto groups = proc_->uiGroups(); ! groups.empty())
        {
            buildGroups(groups);
            if (dynamic_cast<devices::Delay*>(proc_) || dynamic_cast<devices::Reverb*>(proc_))
            {
                effectPanel_ = add<EffectPanel>(proc_, trackIndex_, deviceIndex_, chain_ >= 0); // the title's menu icon expands it
            }
        }
        else if (pluginPanel_ != nullptr)
        {
            // The hosted wrapper exposes parameters through the X/Y assignment menus.
        }
        else if (! proc_->parameters().empty())
        {
            // Any other device: generic controls for its display parameters.
            for (int p : proc_->displayParameters())
            {
                const auto& info = proc_->parameters()[(size_t) p];
                if (info.isToggle)
                {
                    auto* b = add<TextButton>(info.name);
                    tag(b, p);
                    b->isOn = [this, p] { return proc_->getParameter(p) > 0.5f; };
                    b->onClick = [this, p] { proc_->setParameter(p, proc_->getParameter(p) > 0.5f ? 0.0f : 1.0f); };
                    toggles_.push_back(b);
                }
                else
                {
                    knobs_.push_back(add<Knob>(info.name, paramSource(proc_, p)));
                    knobs_.back()->style = Knob::Style::Device; // UI-42: the reference's device knob
                    tag(knobs_.back(), p);
                }
            }
        }
        if (knobs_.size() > 12u)
        {
            pageButton_ = add<TextButton>("Page 1");
            pageButton_->onClick = [this] {
                const size_t count = 12u;
                const size_t macros = knobs_.size();
                knobPage_ = (knobPage_ + 1) % (int) ((macros + count - 1) / count); layout(); repaint();
            };
        }
    }

    // ---- sectioned panels (Delay, Reverb): captioned groups of knobs, toggles and cycle buttons
    static constexpr float kGroupCaption = 14.0f, kKnobWidth = 58.0f, kButtonWidth = 64.0f, kButtonRow = 19.0f,
                           kGroupGap = 14.0f;

    struct GroupUi
    {
        std::string title;
        std::vector<int> params;
        std::vector<Widget*> widgets;
        std::vector<bool> isKnob;
        int knobColumns = 0;
        Rect bounds;
    };

    void buildGroups(const std::vector<DeviceProcessor::UiGroup>& groups)
    {
        for (const auto& g : groups)
        {
            GroupUi ui;
            ui.title = g.title;
            ui.knobColumns = g.knobColumns;
            for (int p : g.params)
            {
                const auto& info = proc_->parameters()[(size_t) p];
                Widget* w = nullptr;
                bool knob = false;
                if (info.isToggle)
                {
                    auto* b = add<TextButton>(info.name);
                    b->isOn = [this, p] { return proc_->getParameter(p) > 0.5f; };
                    b->onClick = [this, p] {
                        const float next = proc_->getParameter(p) > 0.5f ? 0.0f : 1.0f;
                        if (auto* delay = dynamic_cast<devices::Delay*>(proc_)) delay->setParameterLinked(p, next);
                        else proc_->setParameter(p, next);
                        layout();
                        repaint();
                    };
                    w = b;
                }
                else if (! info.choices.empty() && info.choices.size() <= 7)
                {
                    auto* b = add<TextButton>(info.choices.front(), TextButton::Style::Plain);
                    b->onClick = [this, p] {
                        const auto count = (int) proc_->parameters()[(size_t) p].choices.size();
                        proc_->setParameter(p, (float) (((int) std::lround(proc_->getParameter(p)) + 1) % count));
                        layout();
                        repaint();
                    };
                    w = b;
                }
                else
                {
                    auto* dial = add<Knob>(info.name, paramSource(proc_, p));
                    dial->style = Knob::Style::Device; // UI-42: the reference's device knob
                    w = dial;
                    knob = true;
                }
                tag(w, p);
                ui.params.push_back(p);
                ui.widgets.push_back(w);
                ui.isKnob.push_back(knob);
            }
            groups_.push_back(std::move(ui));
        }
    }

    // Knob columns a group currently needs (hidden controls take no room).
    int knobColumnsOf(const GroupUi& g) const
    {
        int knobs = 0;
        for (size_t i = 0; i < g.params.size(); ++i)
            if (g.isKnob[i] && proc_->parameterShown(g.params[i]))
                ++knobs;
        return g.knobColumns > 0 ? g.knobColumns : std::max(3, (knobs + 1) / 2);
    }
    // A group is never narrower than three columns, so the buttons below have room for two slots per row.
    int groupColumns(const GroupUi& g) const { return std::max(3, knobColumnsOf(g)); }

    bool isCycleButton(const GroupUi& g, size_t i) const
    {
        const auto& info = proc_->parameters()[(size_t) g.params[i]];
        return ! g.isKnob[i] && ! info.isToggle && ! info.choices.empty();
    }

    float groupsWidth() const
    {
        float w = 12.0f;
        for (const auto& g : groups_)
        {
            w += (float) groupColumns(g) * kKnobWidth + kGroupGap;
        }
        return w;
    }

    std::string groupSignature() const
    {
        std::string sig;
        for (const auto& g : groups_)
            for (size_t i = 0; i < g.params.size(); ++i)
            {
                sig += proc_->parameterShown(g.params[i]) ? '1' : '0';
                if (! g.isKnob[i] && ! proc_->parameters()[(size_t) g.params[i]].isToggle)
                    sig += std::to_string((int) std::lround(proc_->getParameter(g.params[i])));
            }
        return sig;
    }

    void layoutGroups(Rect r)
    {
        float x = r.x;
        for (size_t gi = 0; gi < groups_.size(); ++gi)
        {
            auto& g = groups_[gi];
            const int cols = groupColumns(g), knobCols = knobColumnsOf(g);
            const float w = (float) cols * kKnobWidth;
            const int perRow = std::max(1, (int) (w / kButtonWidth));
            // Button slots: a cycle button ("Name: choice") spans two slots, a toggle one.
            struct Slot { size_t index; int row, col, span; };
            std::vector<Slot> slots;
            int row = 0, col = 0;
            for (size_t i = 0; i < g.params.size(); ++i)
            {
                if (g.isKnob[i] || ! proc_->parameterShown(g.params[i]))
                    continue;
                const int span = isCycleButton(g, i) && perRow >= 2 ? 2 : 1;
                if (col + span > perRow)
                {
                    ++row;
                    col = 0;
                }
                slots.push_back({i, row, col, span});
                col += span;
            }
            const int rows = slots.empty() ? 0 : row + 1;
            const float knobHeight = std::clamp((r.h - kGroupCaption - 6.0f - (float) rows * kButtonRow) / 2.0f, 36.0f, 62.0f);
            g.bounds = {x, r.y, w, r.h};
            int knobIndex = 0;
            for (size_t i = 0; i < g.params.size(); ++i)
            {
                auto* widget = g.widgets[i];
                widget->visible = proc_->parameterShown(g.params[i]);
                if (widget->visible && g.isKnob[i])
                {
                    widget->setBounds({x + (float) (knobIndex % knobCols) * kKnobWidth,
                                       r.y + kGroupCaption + (float) (knobIndex / knobCols) * knobHeight, kKnobWidth, knobHeight});
                    ++knobIndex;
                }
            }
            const float buttonsTop = r.y + kGroupCaption + 2.0f * knobHeight + 6.0f;
            for (const auto& slot : slots)
            {
                auto* widget = g.widgets[slot.index];
                if (isCycleButton(g, slot.index))
                    if (auto* b = dynamic_cast<TextButton*>(widget))
                    {
                        const auto& info = proc_->parameters()[(size_t) g.params[slot.index]];
                        b->setLabel(info.name + ": " + info.choices[(size_t) std::clamp((int) std::lround(proc_->getParameter(g.params[slot.index])), 0,
                                                                                         (int) info.choices.size() - 1)]);
                    }
                widget->setBounds({x + (float) slot.col * kButtonWidth, buttonsTop + (float) slot.row * kButtonRow,
                                   (float) slot.span * kButtonWidth - 3.0f, 16.0f});
            }
            x += w + kGroupGap;
        }
        shapeSignature_ = groupSignature();
    }

    void tick() override
    {
        updateMapOverlay();
        if (! groups_.empty() && groupSignature() != shapeSignature_)
        {
            layout();
            repaint();
        }
    }

    // At most 2 rows of knobs fit in a device box.
    int knobColumns() const { return std::clamp((int) std::ceil((double) std::min<size_t>(12, knobs_.size()) / 2.0), 4, 6); }

    // Makes a control MIDI-mappable to parameter `index` of this device.
    void tag(Widget* w, int index)
    {
        if (chain_ >= 0)
        {
            mapTargets_.push_back({w, index});
            if (auto* knob = dynamic_cast<Knob*>(w))
                knob->onRightClick = [this, index] { mapToMacro(index, false); };
            return;
        }
        w->midiTarget = midi::ControlTarget{midi::ControlTarget::Kind::DeviceParameter, trackIndex_, deviceIndex_, 0,
                                            proc_->parameters()[(size_t) index].id};
    }

    // Rack chain children: parameter `index` follows the rack's chosen macro over its full range (or, `remove`, no
    // longer follows any macro). One undoable rack edit.
    void mapToMacro(int index, bool remove)
    {
        if (chain_ < 0 || proc_ == nullptr || index < 0 || (size_t) index >= proc_->parameters().size()) return;
        const auto info = proc_->parameters()[(size_t) index];
        const int macro = ctx().rackMacroToMap, chain = chain_, child = child_;
        if (ctx().editDevice) ctx().editDevice(trackIndex_, deviceIndex_, [macro, chain, child, info, remove](auto& rack) {
            if ((size_t) chain >= rack.chains.size() || (size_t) child >= rack.chains[(size_t) chain].devices.size()) return;
            auto& device = rack.chains[(size_t) chain].devices[(size_t) child];
            if (std::none_of(device.parameters.begin(), device.parameters.end(), [&](const auto& p) { return p.path == info.id; }))
            { model::Parameter p; p.path = info.id; p.value = info.defaultValue; p.booleanValue = info.isToggle && ! info.intNode; device.parameters.push_back(std::move(p)); }
            for (auto& p : device.parameters) if (p.path == info.id)
            {
                if (remove) { p.macroIndex = -1; p.midi.channel = -1; }
                else
                {
                    p.macroIndex = macro; p.rangeMin = info.minValue; p.rangeMax = info.maxValue;
                    p.midi.channel = 16; p.midi.isNote = false; p.midi.number = macro;
                }
                p.macroMappingEdited = true;
            }
            rack.chainsEdited = true;
        }, remove ? "Remove Macro Mapping" : "Map Rack Macro");
    }
    int mappedMacro(int index) const
    {
        if (proc_ == nullptr || index < 0 || (size_t) index >= proc_->parameters().size()) return -1;
        const auto& id = proc_->parameters()[(size_t) index].id;
        for (const auto& p : model_.parameters) if (p.path == id) return p.macroIndex;
        return -1;
    }
    // The rack this chain device belongs to (its Map mode shows the overlay).
    int parentRackId() const
    {
        const auto* track = ctx().trackAt(trackIndex_);
        return track && (size_t) deviceIndex_ < track->devices.size() ? track->devices[(size_t) deviceIndex_].id : -1;
    }
    // Rack chain children get the Map-mode overlay as their topmost child (call after construction).
    void addMapOverlay()
    {
        if (chain_ < 0 || proc_ == nullptr) return;
        mapOverlay_ = add<MacroMapOverlay>();
        mapOverlay_->visible = false;
        mapOverlay_->targets = [this]() -> const std::vector<MacroMapOverlay::Target>& { return mapTargets_; };
        mapOverlay_->mappedMacro = [this](int index) { return mappedMacro(index); };
        mapOverlay_->map = [this](int index, bool remove) { mapToMacro(index, remove); };
    }
    void updateMapOverlay()
    {
        if (! mapOverlay_) return;
        const bool on = ctx().rackMapId >= 0 && ctx().rackMapId == parentRackId();
        if (on != mapOverlay_->visible) { mapOverlay_->visible = on; repaint(); }
        mapOverlay_->setBounds({0, kTitle, width(), std::max(0.0f, height() - kTitle)});
    }

    bool isMidiEffect() const { return model::deviceRole(model_) == model::DeviceRole::MidiEffect; }

    // LIB-2: a preset dropped on a top-level device replaces it in place when it is a preset of that device (the app
    // checks the type; any other preset is inserted like a drop on the track).
    bool browserDrop(const BrowserDrag& payload, const MouseEvent& e) override
    {
        if (payload.kind != BrowserDrag::Kind::DevicePreset || chain_ >= 0 || ! ctx().dropDeviceItem) return false;
        auto placed = payload; // UI-84: a preset of another device goes beside this one (the half it was dropped on)
        placed.chainPosition = deviceIndex_ + (e.x >= width() * 0.5f ? 1 : 0);
        ctx().dropDeviceItem(placed, trackIndex_, deviceIndex_, -1, -1, -1);
        return true;
    }
    // UI-84: racks take browser drops into their chain list, so the chain's insertion marker is not drawn over them.
    bool holdsChains() const { return ! model_.chains.empty() || model_.type.ends_with("GroupDevice"); }

    // UI-55: takes the device's output level for the meter in the gap after this box (DetailView paints it).
    bool tickMeter()
    {
        if (proc_ == nullptr) return false;
        const auto peak = proc_->outputMeter.takePeak(), rms = proc_->outputMeter.takeRms();
        bool changed = false;
        for (size_t ch = 0; ch < 2; ++ch)
        {
            const float p = meterDecay(peak[ch], meterPeak_[ch]), r = meterDecay(rms[ch], meterRms_[ch]);
            changed = changed || std::abs(p - meterPeak_[ch]) > 0.0f || std::abs(r - meterRms_[ch]) > 0.0f;
            meterPeak_[ch] = p; meterRms_[ch] = r;
        }
        return changed;
    }
    const std::array<float, 2>& meterPeak() const { return meterPeak_; }
    const std::array<float, 2>& meterRms() const { return meterRms_; }
    IconButton* wavetableFloatButton() const { return wavetableFloat_; }

    // Floating (the chain shows the mini view) <-> docked for this Wavetable instance; `openWindow` false folds the docked
    // dashboard without opening the window. The chain rebuilds on the next layout (placement revision), so nothing here
    // touches this box after the change.
    void placeWavetable(bool floating, bool openWindow = true)
    {
        auto& x = ctx();
        const auto key = x.wavetableKey(trackIndex_, deviceIndex_, chain_, child_);
        if (! key) return;
        x.setWavetableFloating(*key, floating);
        if (floating && openWindow && x.openWavetableWindow) x.openWavetableWindow(*key);
        if (! floating && x.closeWavetableWindow) x.closeWavetableWindow(*key);
        if (x.requestRepaint) x.requestRepaint();
        repaint();
    }
    // UI-83: the device's fold state for this instance; the device's IsExpanded leaf saves it with the set.
    void setChainMinimized(bool minimized)
    {
        auto& x = ctx();
        const auto key = x.wavetableKey(trackIndex_, deviceIndex_, chain_, child_);
        if (! key) return;
        x.setDeviceMinimized(*key, minimized);
        if (x.setDeviceViewValue) x.setDeviceViewValue(trackIndex_, deviceIndex_, chain_, child_, "IsExpanded", minimized ? 0.0 : 1.0);
        if (x.requestRepaint) x.requestRepaint();
        repaint();
    }
    void showWavetableWindow()
    {
        auto& x = ctx();
        if (const auto key = x.wavetableKey(trackIndex_, deviceIndex_, chain_, child_); key && x.openWavetableWindow)
            x.openWavetableWindow(*key);
    }
    int deviceIndex() const { return chain_ < 0 ? deviceIndex_ : -1; }
    // PLG-14i: the built-in Hush's Sidechain switch with no source routed opens the "Sidechain from" track chooser.
    bool chooseSidechainIfUnrouted()
    {
        if (chain_ >= 0) return false; // rack children: no sidechain routing yet
        auto& x = ctx();
        const auto* track = x.trackAt(trackIndex_);
        if (track == nullptr || deviceIndex_ < 0 || (size_t) deviceIndex_ >= track->devices.size()) return false;
        if (track->devices[(size_t) deviceIndex_].sidechain.routed()) return false;
        showSidechainMenu(x, trackIndex_, deviceIndex_);
        return true;
    }

    void openProFaceWindow()
    {
        auto& x = ctx();
        if (const auto key = x.wavetableKey(trackIndex_, deviceIndex_, chain_, child_); key && x.openProFaceWindow) x.openProFaceWindow(*key);
    }

    void openHushWindow()
    {
        auto& x = ctx();
        if (const auto key = x.wavetableKey(trackIndex_, deviceIndex_, chain_, child_); key && x.openHushWindow) x.openHushWindow(*key);
    }

    float preferredWidth() const { return bodyWidth() + sidechainWidth(); }
    bool sidechainOpen() const { return sidechainPanel_ != nullptr && ! ctx().sidechainPanelsClosed.count(model_.id); }
    float sidechainWidth() const
    {
        return sidechainPanel_ == nullptr ? 0.0f : SidechainPanel::kArrowWidth + (sidechainOpen() ? SidechainPanel::kWidth : 0.0f);
    }
    float bodyWidth() const
    {
        if (pluginPanel_) return 150;
        if (referenceFace_) return referenceFace_->preferredWidth(height() > kTitle ? height() - kTitle : ReferenceFace::kDefaultBody);
        if (deviceFace_) return deviceFace_->preferredWidth() + 8 + (mixPanel_ ? MixGainPanel::panelWidth + 4 : 0);
        if (resynth_) return ResynthEditor::preferredWidth + 12;
        if (effectPanel_ && ! expandedControls_) return effectPanel_->preferredWidth() + 8;
        if (lfoCurve_) return 730;
        if (curveLfo_) return CurveLfoEditor::kPreferredWidth + 12;
        if (curveLfoMini_) return CurveLfoMini::kWidth + 12;
        if (proFace_) return proFace_->compactWidthFor(std::max(40.0f, (height() > kTitle ? height() - kTitle : ReferenceFace::kDefaultBody) - 12)) + 12;
        if (hush_) return (std::max(40.0f, (height() > kTitle ? height() - kTitle : ReferenceFace::kDefaultBody) - 12)) * HushFace::kWidth / HushFace::kHeight + 12;
        if (wavetableMini_) return WavetableMiniView::kWidth + 12;
        if (wavetable_) return WavetableEditor::kPreferredWidth + 12;
        if (proc_ == nullptr)
            return 150;
        if (! groups_.empty())
            return groupsWidth();
        if (editorButton_ != nullptr || ! knobs_.empty())
            return (float) knobColumns() * 58 + 16;
        return 160;
    }

    float fixedHeight() const
    {
        return resynth_ ? ResynthEditor::preferredHeight + kTitle + 12.0f : 0;
    }

    void layout() override
    {
        auto r = localBounds();
        auto title = r.removeFromTop(kTitle);
        if (onButton_)
            onButton_->setBounds(Rect{title.x + 3, title.y + 2, 13, 13});
        updateMapOverlay();
        if (referenceFace_)
        {
            referenceFace_->setBounds({0, kTitle, width(), height() - kTitle}); // the face draws the whole body
            if (rackFace_) // Rand at 413..472, Map at 482..532 of the capture's 34-px title (y 17..41 of 12..45)
            {
                const auto span = rackFace_->titleButtonsCapture();
                const float u = span.w / 119.0f, y = kTitle * 5.0f / 34.0f, h = kTitle * 24.0f / 34.0f;
                randButton_->setBounds({span.x, y, 59 * u, h});
                mapButton_->setBounds({span.x + 69 * u, y, 50 * u, h});
            }
            return;
        }
        r = (pluginPanel_ || effectPanel_ || deviceFace_) ? r.reduced(4, 2) : r.reduced(6, 6);
        if (sidechainPanel_) // PLG-22: [Sidechain panel][arrow] on the left of the device's own body
        {
            const bool open = sidechainOpen();
            sidechainPanel_->visible = open;
            if (open) sidechainPanel_->setBounds({r.x, r.y, SidechainPanel::kWidth, r.h});
            const float arrowX = r.x + (open ? SidechainPanel::kWidth : 0.0f);
            sidechainArrow_->setLabel(open ? "\xe2\x97\x80" : "\xe2\x96\xb6");
            sidechainArrow_->setBounds({arrowX, r.centreY() - 8, SidechainPanel::kArrowWidth - 1, 16});
            r.x += sidechainWidth();
            r.w = std::max(10.0f, r.w - sidechainWidth());
        }
        if (resynth_)
        {
            resynth_->setBounds({r.x, r.y, ResynthEditor::preferredWidth, ResynthEditor::preferredHeight});
            return;
        }
        if (foldButton_) foldButton_->setBounds({width() - kTitleIcons - 21, 1, 17, 16}); // where Hush has its window icon
        if (curveLfo_) { curveLfo_->setBounds(r); return; }
        if (curveLfoMini_) { curveLfoMini_->setBounds(r); return; }
        if (proFace_)
        {
            proWindow_->setBounds({width() - kTitleIcons - (foldButton_ ? 42 : 21), 1, 17, 16});
            proFace_->setBounds({r.x, r.y, proFace_->compactWidthFor(r.h), r.h}); // the face keeps its aspect
            return;
        }
        if (hush_)
        {
            hushWindow_->setBounds({width() - kTitleIcons - 21, 1, 17, 16});
            hush_->setBounds({r.x, r.y, r.h * HushFace::kWidth / HushFace::kHeight, r.h}); // the face keeps its aspect
            return;
        }
        if (deviceFace_)
        {
            for (size_t i = 0; i < sampleTabs_.size(); ++i)
                sampleTabs_[i]->setBounds({width() - kTitleIcons - 152 + (float) i * 56, 1, 54, 16});
            if (mixPanel_)
            {
                mixPanel_->setBounds(r.removeFromRight(MixGainPanel::panelWidth));
                r.removeFromRight(4);
            }
            deviceFace_->setBounds(r); return;
        }
        if (pluginPanel_)
        {
            pluginPanel_->setBounds(r);
            if (editorButton_) editorButton_->setBounds({35, 2, 14, 14}); // centred on the ring at (42, 9)
            return;
        }
        if (effectPanel_)
        {
            effectPanel_->visible = ! expandedControls_;
            for (auto& group : groups_) for (auto* widget : group.widgets) widget->visible = expandedControls_;
            if (! expandedControls_) { shapeSignature_ = groupSignature(); effectPanel_->setBounds(r); return; }
        }
        if (wavetableMini_)
        {
            wavetableOpen_->setBounds({width() - kTitleIcons - 40, 1, 17, 16});
            wavetableMini_->setBounds(r);
            return;
        }
        if (wavetable_)
        {
            wavetableFloat_->setBounds({width() - kTitleIcons - 40, 1, 17, 16});
            wavetable_->setBounds(r);
            return;
        }
        if (pageButton_)
        {
            const size_t count = 12u;
            const size_t macros = knobs_.size();
            pageButton_->setLabel("Page " + std::to_string(knobPage_ + 1) + "/" + std::to_string((macros + count - 1) / count));
            pageButton_->setBounds({width() - kTitleIcons - 78, 1, 74, 16});
        }

        if (! groups_.empty())
        {
            layoutGroups(r);
            return;
        }
        if (editorButton_)
            editorButton_->setBounds(r.removeFromTop(20).withWidth(28));
        if (lfoCurve_) { lfoCurve_->setBounds(r.removeFromRight(std::max(80.0f, r.w - 302))); r.removeFromRight(4); }
        const float knobHeight = std::min(62.0f, std::max(32.0f, (r.h - (toggles_.empty() ? 0.0f : 24.0f)) / 2));
        auto knobsArea = r.removeFromTop(std::min(r.h, knobHeight));
        const float kw = 58;
        const size_t cols = (size_t) knobColumns();
        for (size_t i = 0; i < knobs_.size(); ++i)
        {
            knobs_[i]->visible = i / 12 == (size_t) knobPage_;
            if (! knobs_[i]->visible) continue;
            const size_t visibleIndex = i % 12;
            if (visibleIndex > 0 && visibleIndex % cols == 0)
                knobsArea = r.removeFromTop(std::min(r.h, knobHeight));
            knobs_[i]->setBounds(knobsArea.removeFromLeft(kw));
        }
        r.removeFromTop(6);
        auto row = r.removeFromTop(16);
        for (auto* tgl : toggles_)
        {
            if (row.w < 52)
                row = r.removeFromTop(16);
            tgl->setBounds(row.removeFromLeft(52));
            row.removeFromLeft(3);
        }
    }

    // Any press inside the box (title, knobs, buttons) selects the device, so Delete removes the one being worked on. A press
    // on the box itself (title, body) is handled by mouseDown, which also reads Shift / Cmd (DEV-15c multi-selection).
    // DEV-15d: Shift / Cmd on what fills the body (a plug-in's pad and Sidechain panel, a face) extend the selection as on
    // the title. Before, such a press made this device the only one selected, so Shift-clicking plug-ins one by one and
    // pressing Cmd+G grouped just the last one. Knobs and faders keep Shift for fine moves: there Shift leaves a selection
    // the device is part of as it is.
    void descendantPressed(Widget* leaf, const MouseEvent& press) override
    {
        if (leaf == this) return;
        const bool modifier = ! press.right && (press.shift || press.cmd);
        const bool fineMove = press.shift && (dynamic_cast<Knob*>(leaf) != nullptr || dynamic_cast<Fader*>(leaf) != nullptr);
        if (modifier && ! fineMove) { pick(press.shift, press.cmd); return; }
        if (chain_ >= 0) return;
        if (modifier && ctx().isDeviceSelected(trackIndex_, selectionPath(), model_.id)) return;
        pick(false, false);
    }

    std::vector<int> selectionPath() const { return chain_ < 0 ? std::vector<int>{} : std::vector<int>{deviceIndex_, chain_}; }
    void pick(bool shift, bool cmd)
    {
        auto& x = ctx();
        x.selectDevice(trackIndex_, selectionPath(), model_.id, shift, cmd);
        const auto count = x.selectedDeviceIds().size();
        x.statusText = count > 1 ? std::to_string(count) + " devices selected (Cmd+G groups them)" : model_.displayName;
        if (parent_) parent_->repaint();
        repaint();
    }

    bool showsTitleIcons() const { return chain_ < 0 && width() >= 120; }
    // Hot-swap and preset saving do not exist yet (UI-42b): the status bar says so. The menu circle opens the device
    // menu, or (Delay / Reverb) shows the full parameter set, as the reference's menu does for those devices.
    void titleIconClicked(int icon, const MouseEvent& e)
    {
        if (icon == 0) { ctx().statusText = "Hot-swapping presets is not available yet"; repaint(); return; }
        if (icon == 1) { ctx().statusText = "Saving device presets is not available yet"; repaint(); return; }
        if (effectPanel_)
        {
            expandedControls_ = ! expandedControls_;
            if (parent_) parent_->layout();
            repaint();
            return;
        }
        auto menu = e;
        menu.right = true;
        mouseDown(menu);
    }

    void mouseDown(const MouseEvent& e) override
    {
        // DEV-15c: a right-click keeps a selection the device is part of (the menu's Group groups all of it).
        const bool keepGroup = chain_ < 0 && e.y < kTitle && ! e.shift && ! e.cmd
                            && ctx().isDeviceSelected(trackIndex_, {}, model_.id) && ctx().selectedDeviceIds().size() > 1;
        if (! keepGroup && (! e.right || ! ctx().isDeviceSelected(trackIndex_, selectionPath(), model_.id)))
            if (chain_ < 0 || e.y < kTitle) pick(! e.right && e.shift, ! e.right && e.cmd);
        if (chain_ >= 0)
        {
            // A rack's child: its menu has what applies inside a rack (PLG-16f: Replace with a Sonora device).
            if (e.right && e.y < kTitle) showDeviceContextMenu(ctx(), trackIndex_, {deviceIndex_, chain_, child_});
            return;
        }
        if (! e.right && e.y < kTitle && showsTitleIcons())
            for (int i = 0; i < 3; ++i)
                if (std::hypot(e.x - (width() - kTitleIconRight[i]), e.y - kTitle * 0.5f) <= kTitleIconSize * 0.5f + 1)
                {
                    titleIconClicked(i, e);
                    return;
                }
        if (! e.right)
        {
            titlePressed_ = e.y < kTitle;
            collapseOnClick_ = keepGroup;
            pressX_ = e.x; pressY_ = e.y;
            if (titlePressed_)
            {
                dragOriginX_ = bounds_.x; dragOriginY_ = bounds_.y;
                if (auto* detail = dynamic_cast<DetailView*>(parent_))
                    detail->beginDeviceDrag(model_.id, dragOriginX_ + e.x, dragOriginY_ + e.y);
            }
            return;
        }
        showDeviceContextMenu(ctx(), trackIndex_, {deviceIndex_}); // ui/DeviceMenu: Delete, ..., Replace with Sonora
    }

    void mouseDrag(const MouseEvent& e) override
    {
        if (std::hypot(e.x - pressX_, e.y - pressY_) >= 5) collapseOnClick_ = false;
        if (titlePressed_)
            if (auto* detail = dynamic_cast<DetailView*>(parent_)) detail->updateDeviceDrag(dragOriginX_ + e.x, dragOriginY_ + e.y);
    }

    void mouseUp(const MouseEvent& e) override
    {
        if (! titlePressed_) return;
        titlePressed_ = false;
        if (collapseOnClick_ && std::hypot(e.x - pressX_, e.y - pressY_) < 5) pick(false, false);
        // Committing can destroy this box. No member access after forwarding the release.
        if (auto* detail = dynamic_cast<DetailView*>(parent_)) detail->endDeviceDrag(dragOriginX_ + e.x, dragOriginY_ + e.y);
    }

    void paint(SkCanvas& c, const Theme& t) override
    {
        auto r = localBounds();
        // The Swiss Army Meter (a third-party Max patch) keeps its own dark body in every theme, as in the original.
        const bool darkBody = deviceFace_ && deviceFace_->kind() == DeviceFace::Kind::Meter;
        paint::fillRounded(c, r, 3, darkBody ? SkColorSetRGB(0x33, 0x33, 0x33) : t.color("SurfaceBackground"));
        auto title = r.removeFromTop(kTitle);
        const bool picked = ctx().isDeviceSelected(trackIndex_, selectionPath(), model_.id);
        // Every device's title band is lighter than its body in the reference (native and plugin alike).
        const SkColor band = picked ? paint::mix(t.color("SurfaceHighlight"), t.color("ChosenAlternative"), 0.2f) : t.color("SurfaceHighlight");
        paint::fillRounded(c, title, 3, band); // rounded top corners, square where it meets the body
        paint::fill(c, {title.x, title.y + 3, title.w, title.h - 3}, band);
        // UI-83: title icons left of the hot-swap / save / menu circles (fold arrow, window) end the name before them.
        float titleWidgets = width() - kTitleIcons;
        for (const Widget* icon : {static_cast<const Widget*>(proWindow_), static_cast<const Widget*>(foldButton_), static_cast<const Widget*>(wavetableOpen_), static_cast<const Widget*>(wavetableFloat_)})
            if (icon != nullptr) titleWidgets = std::min(titleWidgets, icon->bounds().x);
        const Rect nameRect = pluginPanel_ ? Rect{52, 0, width() - 56 - kTitleIcons, kTitle}
                              : rackFace_  ? Rect{20, 0, std::max(10.0f, randButton_->bounds().x - 24), kTitle}
                                           : Rect{20, 0, std::max(10.0f, titleWidgets - 24), kTitle};
        if (pluginPanel_)
        {
            ctl::triangle(c, 24, 9, 7, 6, ctl::Dir::Down, t.color("ControlForeground"));
            SkPaint ring;
            ring.setAntiAlias(true); ring.setStyle(SkPaint::kStroke_Style); ring.setStrokeWidth(1); ring.setColor(t.color("ControlContrastFrame"));
            c.drawCircle(24, 9, 6.5f, ring);
            c.drawCircle(42, 9, 6.5f, ring);
        }
        const auto name = deviceFace_ && deviceFace_->kind() == DeviceFace::Kind::Simpler && ! model_.sampleParts.empty()
            && (model_.displayName == "Sonora Simpler" || model_.displayName == "Simpler" || model_.displayName.empty()) ? model_.sampleParts[0].name : model_.displayName;
        paint::text(c, name, sampleTabs_.empty() ? nameRect : Rect{28, 0, width() - kTitleIcons - 184, kTitle}, proc_ ? t.color("ControlForeground") : t.color("TextDisabled"),
                    t.metrics.fontSize, Align::Left, true);
        if (showsTitleIcons())
            for (int i = 0; i < 3; ++i)
                titleIcon(c, (TitleIcon) i, width() - kTitleIconRight[i], kTitle * 0.5f, kTitleIconSize,
                          i == 2 && effectPanel_ && expandedControls_ ? t.color("ChosenDefault") : t.color("ControlForeground"));
        if (pluginPanel_) paint::stroke(c, localBounds(), t.color("ControlContrastFrame"));
        for (size_t gi = 0; gi < (effectPanel_ && ! expandedControls_ ? 0 : groups_.size()); ++gi)
        {
            const auto& g = groups_[gi];
            if (g.bounds.isEmpty()) continue;
            paint::text(c, g.title, {g.bounds.x, g.bounds.y, g.bounds.w, kGroupCaption},
                        t.color("TextDisabled"), t.metrics.smallFontSize, Align::Left, true);
            if (gi + 1 < groups_.size())
                paint::fill(c, {g.bounds.x + g.bounds.w + kGroupGap * 0.5f - 0.5f, g.bounds.y, 1.0f, g.bounds.h},
                            t.color("ControlContrastFrame"));
        }

        if (proc_ == nullptr && ! pluginPanel_)
        {
            const auto* track = ctx().trackAt(trackIndex_);
            const bool deactivated = track && track->deactivated; // TRK-1: no processors are built, the device itself is fine
            std::string why = deactivated ? "Track deactivated"
                              : model_.kind == model::DeviceKind::MaxForLive ? "Max for Live is not supported"
                              : model_.plugin ? "Plugin not found / failed to load"
                                              : "Not implemented yet";
            paint::text(c, why, r.reduced(8, 0).withHeight(40), t.color("TextDisabled"), t.metrics.fontSize);
            paint::text(c, deactivated ? "Activate Track to load it" : model_.type, r.reduced(8, 0).translated(0, 22).withHeight(40), t.color("TextDisabled"),
                        t.metrics.smallFontSize);
        }
        else if (proc_ && proc_->name().find("(placeholder)") != std::string::npos)
        {
            paint::text(c, "Placeholder sine synth", r.reduced(8, 0).withHeight(30), t.color("ChosenAlert"),
                        t.metrics.fontSize);
        }
    }

private:
    bool titlePressed_ = false, collapseOnClick_ = false;
    float pressX_ = 0, pressY_ = 0;
    float dragOriginX_ = 0, dragOriginY_ = 0;
    const model::Device& model_;
    DeviceProcessor* proc_;
    int trackIndex_ = 0, deviceIndex_ = 0;
    int chain_ = -1, child_ = -1, knobPage_ = 0;
    EffectPanel* effectPanel_ = nullptr;
    PluginPanel* pluginPanel_ = nullptr;
    bool expandedControls_ = false;
    DeviceFace* deviceFace_ = nullptr;
    MixGainPanel* mixPanel_ = nullptr;
    ReferenceFace* referenceFace_ = nullptr;
    RackFace* rackFace_ = nullptr;
    TextButton *randButton_ = nullptr, *mapButton_ = nullptr;
    MacroMapOverlay* mapOverlay_ = nullptr;
    std::vector<MacroMapOverlay::Target> mapTargets_; // rack chain children: controls Map mode can map
    ResynthEditor* resynth_ = nullptr;
    std::vector<TextButton*> sampleTabs_;
    LfoCurveEditor* lfoCurve_ = nullptr;
    CurveLfoEditor* curveLfo_ = nullptr;
    CurveLfoMini* curveLfoMini_ = nullptr; // UI-83: folded to its graph
    IconButton* foldButton_ = nullptr;     // UI-83: the title arrow (Curve LFO, Prism)
    ProFace* proFace_ = nullptr; // PLG-23
    IconButton* proWindow_ = nullptr;
    SidechainPanel* sidechainPanel_ = nullptr;
    TextButton* sidechainArrow_ = nullptr;
    HushFace* hush_ = nullptr;
    IconButton* hushWindow_ = nullptr;
    WavetableEditor* wavetable_ = nullptr;
    WavetableMiniView* wavetableMini_ = nullptr; // UI-83: floating dashboard, compact view in the chain
    IconButton *wavetableFloat_ = nullptr, *wavetableOpen_ = nullptr;
    TextButton* pageButton_ = nullptr;
    TextButton* onButton_ = nullptr;
    IconButton* editorButton_ = nullptr;
    std::vector<GroupUi> groups_;
    std::string shapeSignature_;
    std::vector<Knob*> knobs_;
    std::vector<TextButton*> toggles_;
    std::array<float, 2> meterPeak_{}, meterRms_{}; // UI-55: decaying chain-meter levels
};

// UI-55: the gap after every device is a stereo level meter of that device's output, as in the reference (from a
// capture: two thin rails centred in the gap over the middle of the body, RMS solid, the peak above it dimmed with a
// brighter cap, 0 dB mark near the top). Scale and colours are the mixer meter's (Fader).
Rect chainMeterRect(const Rect& box, const Rect& body)
{
    return {box.right() + kDeviceGap * 0.5f - 2.25f, body.y + body.h * 0.2f, 4.5f, body.h * 0.57f};
}

void paintChainMeter(SkCanvas& c, const Theme& t, const Rect& r, const std::array<float, 2>& peak, const std::array<float, 2>& rms)
{
    const auto background = t.color("MeterBackground");
    const float bar = (r.w - 1.5f) * 0.5f;
    for (size_t ch = 0; ch < 2; ++ch)
    {
        const Rect rail{r.x + (float) ch * (bar + 1.5f), r.y, bar, r.h};
        paint::fill(c, rail, background);
        const auto height = [&](float gain) { return rail.h * Fader::gainToPosition(gain); };
        if (const float h = height(peak[ch]); h > 0)
        {
            const auto colour = Fader::meterColour(peak[ch], false);
            paint::fill(c, {rail.x, rail.bottom() - h, rail.w, h}, paint::mix(colour, background, 0.4f));
            paint::fill(c, {rail.x, rail.bottom() - h, rail.w, std::min(h, 1.0f)}, paint::mix(colour, background, 0.15f));
        }
        if (const float h = height(rms[ch]); h > 0)
            paint::fill(c, {rail.x, rail.bottom() - h, rail.w, h}, Fader::meterColour(rms[ch], false));
        const float zero = rail.bottom() - height(1.0f);
        paint::line(c, rail.x, zero, rail.right(), zero, paint::withAlpha(t.color("ControlDisabled"), 180), 0.6f);
    }
}
} // namespace

// UI-27 / UI-83: a Sonora Prism shows its mini view in the chain while its editor floats in its own window; a Sonora
// Curve LFO shows only its graph while folded.
static bool compactDevice(const UiContext& x, int device, int chain, int child)
{
    const auto* track = x.trackAt(x.selectedTrack);
    if (track == nullptr || device < 0 || (size_t) device >= track->devices.size()) return false;
    const auto* model = &track->devices[(size_t) device];
    if (chain >= 0)
    {
        if ((size_t) chain >= model->chains.size() || child < 0 || (size_t) child >= model->chains[(size_t) chain].devices.size()) return false;
        model = &model->chains[(size_t) chain].devices[(size_t) child];
    }
    if (model->type != "SonoraWavetable" && model->type != "SonoraCurveLfo" && model->type != "SonoraPhaseAlign") return false;
    const auto key = x.wavetableKey(x.selectedTrack, device, chain, child);
    if (! key) return false;
    return model->type == "SonoraWavetable" ? x.isWavetableFloating(*key) : x.isDeviceMinimized(*key, model);
}

bool DetailView::needsRebuild() const
{
    const auto& x = ctx();
    return builtSong_ != x.song || builtGraph_ != x.graph || builtTrack_ != x.selectedTrack || builtTab_ != (int) x.detailTab
        || builtStructure_ != x.trackStructure() || builtRack_ != x.selectedRackId || builtChain_ != x.selectedRackChain
        || builtPlacement_ != x.wavetablePlacementRevision;
}

void DetailView::clearContents()
{
    cancelDeviceDrag();
    removeAllChildren();
    panelSplit_ = nullptr;
    boxes_.clear();
    builtSong_ = builtGraph_ = nullptr;
    builtTab_ = -1;
}

void DetailView::syncHiddenOverview(float availableWidth)
{
    // UI-54c: the status bar still paints the boxes while the panel is hidden.
    // Observe beginDeviceEdit's temporary null song before the vector moves.
    // The restored song and graph may have exactly the same addresses.
    if (ctx().detailTab != DetailTab::Devices || ! ctx().song)
    {
        if (builtTab_ >= 0) clearContents();
        return;
    }
    if (needsRebuild() || std::abs(width() - availableWidth) > 0.01f)
        setBounds({0, 0, availableWidth, height() > 0 ? height() : 200.0f});
}

void DetailView::rebuild()
{
    clearContents();
    auto& x = ctx();
    builtSong_ = x.song;
    builtGraph_ = x.graph;
    builtStructure_ = x.trackStructure();
    builtTrack_ = x.selectedTrack;
    builtTab_ = (int) x.detailTab;
    builtRack_ = x.selectedRackId; builtChain_ = x.selectedRackChain;
    builtPlacement_ = x.wavetablePlacementRevision;
    if (! x.song) return;
    if (scrollTrack_ != x.selectedTrack)
    {
        lastBoxCount_ = -1;
        scrollX_ = 0;
    }
    scrollTrack_ = x.selectedTrack;

    if (x.detailTab == DetailTab::Clip)
    {
        add<ClipControls>();
        add<PianoRoll>();
        add<MpeEditor>();
        add<ClipEnvelopeEditor>();
        add<SampleView>();
        auto* split = add<Splitter>(Splitter::Orientation::Vertical);
        split->getSize = [this] { return ctx().theme.metrics.clipPanelWidth * (float) clipColumns_; };
        split->setSize = [this](float w) {
            ctx().theme.metrics.clipPanelWidth = std::clamp(w / (float) clipColumns_, 150.0f, std::max(150.0f, width() * 0.6f));
            layout();
            repaint();
        };
        split->finished = [this] { if (ctx().layoutChanged) ctx().layoutChanged(); };
        panelSplit_ = split;
        return;
    }

    if (x.detailTab == DetailTab::Monitor)
    {
        add<MonitorPanel>();
        return;
    }

    const auto* track = x.trackAt(x.selectedTrack);
    if (track == nullptr)
        return;
    const engine::TrackNode* node = nullptr;
    if (x.graph != nullptr && (size_t) x.selectedTrack < x.graph->nodes.size())
        node = &x.graph->nodes[(size_t) x.selectedTrack];

    for (size_t i = 0; i < track->devices.size(); ++i)
    {
        DeviceProcessor* proc = node && i < node->processorForModelDevice.size() ? node->processorForModelDevice[i]
                                                                                  : nullptr;
        boxes_.push_back(add<DeviceBox>(track->devices[i], proc, x.selectedTrack, (int) i, -1, -1, compactDevice(x, (int) i, -1, -1)));
        const auto& model = track->devices[i];
        auto* rack = dynamic_cast<devices::RackProcessor*>(proc);
        if (rack && model.id == x.selectedRackId && x.selectedRackChain >= 0)
        {
            const auto ci = (size_t) x.selectedRackChain;
            if (ci < model.chains.size() && ci < rack->chains().size())
                for (size_t di = 0; di < model.chains[ci].devices.size(); ++di)
                {
                    const auto& processors = rack->chains()[ci].processorForModelDevice;
                    auto* child = di < processors.size() ? processors[di] : nullptr;
                    auto* box = add<DeviceBox>(model.chains[ci].devices[di], child, x.selectedTrack, (int) i, (int) ci, (int) di,
                                               compactDevice(x, (int) i, (int) ci, (int) di));
                    box->addMapOverlay(); // UI-66: the rack's Map mode
                    boxes_.push_back(box);
                }
        }
    }
}

void DetailView::layout()
{
    auto& x = ctx();
    if (needsRebuild()) rebuild();
    // beginDeviceEdit detaches the song temporarily. Keep both the viewport and the last real count.
    if (! x.song) return;
    if (x.detailTab == DetailTab::Clip)
    {
        const auto* clip = x.selectedClip();
        const bool audio = clip && clip->kind == model::Clip::Kind::Audio;
        clipColumns_ = 1;
        for (auto& child : children_)
            if (auto* panel = dynamic_cast<ClipControls*>(child.get()))
                clipColumns_ = std::max(1, panel->columnsFor(height() - 22));
        for (auto& child : children_)
        {
            const bool sidebarPanel = dynamic_cast<ClipControls*>(child.get()) != nullptr;
            const bool envelopes = dynamic_cast<ClipEnvelopeEditor*>(child.get()) != nullptr;
            const bool mpe = dynamic_cast<MpeEditor*>(child.get()) != nullptr;
            if (child.get() == panelSplit_)
            {
                child->visible = true;
                child->setBounds({sidebarWidth() - 3, 22, 6, height() - 22});
                continue;
            }
            child->visible = sidebarPanel ? true
                                          : (dynamic_cast<SampleView*>(child.get()) ? audio : ! audio && (x.clipMpeVisible ? mpe : ! mpe && envelopes == x.clipEnvelopesVisible));
            const float sidebar = sidebarWidth();
            child->setBounds(sidebarPanel ? Rect{0, 22, sidebar, height() - 22}
                                          : Rect{sidebar, 22, width() - sidebar, height() - 22});
        }
        return;
    }
    if (x.detailTab == DetailTab::Monitor)
    {
        for (auto& child : children_)
            child->setBounds({0, 22, width(), height() - 22});
        return;
    }
    // A newly added device scrolls into view (the chain can be wider than the view), like Live.
    if ((int) boxes_.size() > lastBoxCount_ && lastBoxCount_ >= 0)
        scrollX_ = std::max(0.0f, contentWidth() - width() + 12);
    lastBoxCount_ = (int) boxes_.size();
    scrollX_ = std::clamp(scrollX_, 0.0f, std::max(0.0f, contentWidth() - width() + 12));
    // Faces that scale with their height size their width from it, and the scrollbar (which takes height) depends on
    // the total width: settle the heights first, then place every box with the same height.
    for (int pass = 0; pass < 2; ++pass)
    {
        const float chainHeight = height() - 6 - (scrollbarVisible() ? 7.0f : 0.0f);
        for (auto* b : boxes_)
        {
            const float fixedHeight = static_cast<DeviceBox*>(b)->fixedHeight();
            b->setBounds({b->bounds().x, 3, b->width(), fixedHeight > 0 ? fixedHeight : chainHeight});
        }
    }
    float px = kChainStart - scrollX_;
    bool placedInstrumentSlot = false;
    for (auto* b : boxes_)
    {
        if (! placedInstrumentSlot && ! static_cast<DeviceBox*>(b)->isMidiEffect())
        {
            px += instrumentSlotWidth();
            placedInstrumentSlot = true;
        }
        const float w = static_cast<DeviceBox*>(b)->preferredWidth();
        b->setBounds({px, 3, w, b->height()});
        b->cornerRadius = 3;
        px += w + kDeviceGap;
    }
}

float DetailView::chainWidth() const
{
    float total = instrumentSlotWidth();
    for (auto* b : boxes_)
        total += static_cast<DeviceBox*>(b)->preferredWidth() + kDeviceGap;
    return total;
}

float DetailView::contentWidth() const { return chainWidth() + 180.0f; }

bool DetailView::scrollbarVisible() const
{
    return ctx().detailTab == DetailTab::Devices && ! boxes_.empty() && contentWidth() + 6 > width();
}

// The thumb of the horizontal scrollbar along the bottom edge of the device chain.
Rect DetailView::scrollbarThumb() const
{
    const float trackW = std::max(1.0f, width() - 12.0f);
    const float visible = std::clamp(width() / std::max(1.0f, contentWidth() + 6), 0.05f, 1.0f);
    const float range = std::max(1.0f, contentWidth() - width() + 12);
    const float thumbW = std::max(30.0f, trackW * visible);
    const float x = 6 + (trackW - thumbW) * std::clamp(scrollX_ / range, 0.0f, 1.0f);
    return {x, height() - 8.0f, thumbW, 5.0f};
}

void DetailView::tick()
{
    auto& x = ctx();
    if (outsideDrag_ && ! (x.browserDrag && x.browserDrag->kind == BrowserDrag::Kind::TrackDevice)) cancelDeviceDrag();
    if (deviceDragging_ && ! outsideDrag_ && dragY_ >= 0 && dragY_ < height())
    {
        const float amount = dragX_ < 28 ? -18.0f : dragX_ > width() - 28 ? 18.0f : 0.0f;
        const float next = std::clamp(scrollX_ + amount, 0.0f, std::max(0.0f, contentWidth() - width() + 12));
        if (std::abs(next - scrollX_) > 0.01f) { scrollX_ = next; layout(); updateDeviceDropTarget(); repaint(); }
    }
    if (needsRebuild())
    {
        layout();
        repaint();
    }
    if (x.detailTab == DetailTab::Devices)
    {
        bool metersChanged = false;
        for (auto* box : boxes_)
            metersChanged = static_cast<DeviceBox*>(box)->tickMeter() || metersChanged;
        if (metersChanged) repaint();
    }
}

Rect DetailView::chainMeterBounds(int box) const
{
    if (box < 0 || box >= (int) boxes_.size()) return {};
    return chainMeterRect(boxes_[(size_t) box]->bounds(), {3, 3, width() - 6, height() - 6 - (scrollbarVisible() ? 7.0f : 0.0f)});
}

void DetailView::mouseDrag(const MouseEvent& e)
{
    if (! draggingScrollbar_)
        return;
    const float trackW = std::max(1.0f, width() - 12.0f);
    const float thumbW = scrollbarThumb().w;
    const float range = std::max(1.0f, contentWidth() - width() + 12);
    scrollX_ = std::clamp(scrollGrabX_ + (e.x - scrollGrabMouseX_) * range / std::max(1.0f, trackW - thumbW), 0.0f, range);
    layout();
    repaint();
}

void DetailView::mouseUp(const MouseEvent&) { draggingScrollbar_ = false; }

float DetailView::sidebarWidth() const
{
    // The clip panel's boxes flow into extra columns when the view is short (ClipControls::columnsFor).
    const float column = std::clamp(ctx().theme.metrics.clipPanelWidth, 150.0f, std::max(150.0f, width() * 0.6f));
    return std::min(column * (float) clipColumns_, std::max(column, width() - 240.0f));
}

float DetailView::notesTabsX() const
{
    return std::max(sidebarWidth() + 8.0f, std::min(width() - 464.0f, sidebarWidth() + (width() - sidebarWidth()) * 0.5f - 117.0f));
}

Rect DetailView::noteTabBounds(int tab) const
{
    return {notesTabsX() + (float) tab * 78, 2, 74, 17};
}

Rect DetailView::tabRect(int tab) const
{
    return {width() - 222.0f + (float) tab * 72.0f, 2, 68, 17};
}

void DetailView::mouseDown(const MouseEvent& e)
{
    if (scrollbarVisible() && e.y >= height() - 11)
    {
        const Rect thumb = scrollbarThumb();
        if (thumb.reduced(0, -3).contains(e.x, e.y))
        {
            draggingScrollbar_ = true;
            scrollGrabX_ = scrollX_;
            scrollGrabMouseX_ = e.x;
        }
        else // a click on the track pages towards the pointer
        {
            scrollX_ += e.x < thumb.x ? -width() * 0.8f : width() * 0.8f;
            layout();
            repaint();
        }
        return;
    }
    if (ctx().detailTab == DetailTab::Clip && ctx().selectedClip() && ctx().selectedClip()->kind == model::Clip::Kind::Midi)
        for (int tab = 0; tab < 3; ++tab)
            if (noteTabBounds(tab).contains(e.x, e.y))
            {
                ctx().clipEnvelopesVisible = tab == 1; ctx().clipMpeVisible = tab == 2;
                if (tab == 2) for (const auto& child : children_) if (auto* roll = dynamic_cast<PianoRoll*>(child.get()); roll && ! roll->selectedNotes().empty())
                    for (const auto& editor : children_) if (auto* mpe = dynamic_cast<MpeEditor*>(editor.get())) mpe->selectNote(*roll->selectedNotes().begin());
                layout(); repaint(); return;
            }
    for (int tab = 0; ctx().detailTab != DetailTab::Devices && tab < 3; ++tab)
        if (tabRect(tab).contains(e.x, e.y))
        {
            ctx().detailTab = static_cast<DetailTab>(tab);
            layout();
            repaint();
            return;
        }
}

void DetailView::paint(SkCanvas& c, const Theme& t)
{
    paint::fill(c, localBounds(), t.color("Desktop"));
    if (ctx().detailTab == DetailTab::Devices)
    {
        Rect body{3, 3, width() - 6, height() - 6 - (scrollbarVisible() ? 7.0f : 0.0f)};
        if (instrumentSlotWidth() > 0)
        {
            const Rect slot{instrumentSlotX(), body.y, instrumentSlotWidth() - kDeviceGap, body.h};
            paint::fillRounded(c, slot, 3, t.color("SurfaceBackground"));
            paint::text(c, "Drop Instrument", {slot.x, slot.centreY() - 15, slot.w, 14}, t.color("ControlForeground"), t.metrics.fontSize + 1, Align::Centre);
            paint::text(c, "Here", {slot.x, slot.centreY(), slot.w, 14}, t.color("ControlForeground"), t.metrics.fontSize + 1, Align::Centre);
        }
        SkPaint rail;
        rail.setAntiAlias(true); rail.setColor(t.color("ControlContrastFrame"));
        if (const auto* track = ctx().trackAt(ctx().selectedTrack); track && track->kind == model::TrackKind::Midi)
            for (int i = 0; i < 21; ++i) c.drawCircle(4 - scrollX_, body.centreY() - 50 + (float) i * 5, 1.3f, rail);
        for (auto* box : boxes_)
        {
            const auto* device = static_cast<DeviceBox*>(box);
            paintChainMeter(c, t, chainMeterRect(box->bounds(), body), device->meterPeak(), device->meterRms());
        }
        const float end = kChainStart + chainWidth() - scrollX_;
        Rect drop{end, body.y, std::max(0.0f, width() - end - 3), body.h};
        paint::fillRounded(c, drop, 3, t.color("SurfaceBackground"));
        if (drop.w > 110) paint::text(c, "Drop Audio Effects Here", drop, t.color("ControlForeground"), t.metrics.fontSize, Align::Centre);
        if (scrollbarVisible())
        {
            paint::fill(c, {6, height() - 8, width() - 12, 5}, t.color("SurfaceArea"));
            paint::fillRounded(c, scrollbarThumb(), 2, t.color("TextDisabled"));
        }
        return;
    }
    paint::fill(c, localBounds(), t.color("SurfaceBackground"));
    if (scrollbarVisible())
    {
        paint::fill(c, {6, height() - 8.0f, width() - 12.0f, 5}, paint::withAlpha(t.color("SurfaceArea"), 120));
        paint::fillRounded(c, scrollbarThumb(), 2.5f, paint::mix(t.color("ControlForeground"), t.color("SurfaceBackground"), 0.55f));
    }
    const std::string title = ctx().trackDisplayName(ctx().selectedTrack);
    paint::text(c, title, {8, 3, width() - 230, 16}, t.color("ControlForeground"), t.metrics.fontSize, Align::Left, true);
    if (ctx().detailTab == DetailTab::Clip && ctx().selectedClip() && ctx().selectedClip()->kind == model::Clip::Kind::Midi)
        for (int tab = 0; tab < 3; ++tab)
        {
            const Rect r = noteTabBounds(tab);
            const bool on = tab == 2 ? ctx().clipMpeVisible : ! ctx().clipMpeVisible && ctx().clipEnvelopesVisible == (tab == 1);
            ctl::framed(c, t, r, on ? t.color("ControlBackground") : t.color("SurfaceBackground"));
            paint::text(c, tab == 0 ? "Notes" : tab == 1 ? "Envelopes" : "MPE", r, t.color("ControlForeground"), t.metrics.fontSize, Align::Centre);
        }
    for (int tab = 0; tab < 3; ++tab)
    {
        const auto r = tabRect(tab);
        const bool on = (int) ctx().detailTab == tab;
        ctl::framed(c, t, r, on ? t.color("ChosenDefault") : t.color("ControlTextBack"));
        paint::text(c, tab == 0 ? "Devices" : tab == 1 ? "Clip" : "Monitor", r, t.color("ControlForeground"), t.metrics.fontSize, Align::Centre);
    }
    if (ctx().detailTab == DetailTab::Clip && ! ctx().selectedClip())
        paint::text(c, "No clip selected.", localBounds().reduced(0, 20), t.color("ControlForeground"), t.metrics.fontSize + 1, Align::Centre);
}

void DetailView::paintOverChildren(SkCanvas& c, const Theme& t)
{
    // UI-84: a device dragged from the browser over the chain shows where it will be inserted.
    if (const auto& drag = ctx().browserDrag; drag && ! deviceDragging_ && takesChainDrop(*drag))
    {
        const auto origin = boundsInRoot();
        const float x = ctx().browserDragX - origin.x, y = ctx().browserDragY - origin.y;
        const bool overRack = std::any_of(boxes_.begin(), boxes_.end(), [&](Widget* box) {
            return box->bounds().contains(x, y) && static_cast<DeviceBox*>(box)->holdsChains();
        });
        if (localBounds().contains(x, y) && ! overRack)
        {
            const float at = chainGapX(browserInsertIndex(*drag, chainGapAt(x)));
            const auto accent = t.color("ChosenAlternative");
            paint::line(c, at, 4, at, height() - 6, accent, 2.5f);
            ctl::triangle(c, at, 6, 7, 6, ctl::Dir::Down, accent);
        }
    }
    if (deviceDragging_ && ! outsideDrag_)
    {
        const auto accent = t.color(deviceDropAllowed_ ? "ChosenAlternative" : "ChosenRecord");
        paint::line(c, insertionX_, 4, insertionX_, height() - 6, accent, 2.5f);
        ctl::triangle(c, insertionX_, 6, 7, 6, ctl::Dir::Down, accent);
        const Rect label{std::clamp(dragX_ + 10, 4.0f, std::max(4.0f, width() - 160)),
                         std::clamp(dragY_ + 16, 4.0f, std::max(4.0f, height() - 25)), 150, 21};
        paint::fillRounded(c, label, 3, t.color("ControlBackground"));
        paint::stroke(c, label, accent);
        paint::text(c, dragLabel_, label.reduced(5, 0), t.color("ControlForeground"), t.metrics.fontSize);
    }
    SkPaint frame;
    frame.setAntiAlias(true);
    frame.setStyle(SkPaint::kStroke_Style);
    frame.setStrokeWidth(2);
    frame.setColor(t.color("ControlContrastFrame"));
    c.drawRoundRect(localBounds().reduced(1).sk(), 4, 4, frame);
}

bool DetailView::keyPressed(const KeyEvent& k)
{
    auto& x = ctx();
    if (visible && x.detailTab == DetailTab::Clip && k.cmd && ! k.alt && ! k.shift && k.keyCode == juce::KeyPress::returnKey)
        for (const auto& child : children_) if (auto* panel = dynamic_cast<ClipControls*>(child.get()); panel && panel->keyPressed(k)) return true;
    if (dragDeviceId_ >= 0 && k.keyCode == juce::KeyPress::escapeKey) { cancelDeviceDrag(); repaint(); return true; }
    if (visible && x.detailTab == DetailTab::Devices && k.cmd && ! k.alt && (k.textChar == 'g' || k.textChar == 'G'))
    {
        // DEV-15c: Cmd+G groups the selected devices, Shift+Cmd+G ungroups the selected rack.
        if (k.shift) { if (x.ungroupSelectedDevice) x.ungroupSelectedDevice(); }
        else if (x.groupSelectedDevices) x.groupSelectedDevices();
        layout();
        repaint();
        return true;
    }
    if (! visible || x.detailTab != DetailTab::Devices || x.selectedDeviceId < 0)
        return false;
    if (k.cmd || k.alt || (k.keyCode != juce::KeyPress::deleteKey && k.keyCode != juce::KeyPress::backspaceKey))
        return false;
    if (! x.deleteSelectedDevice())
        return false;
    layout();
    repaint();
    return true;
}

bool DetailView::mouseWheel(const MouseEvent& e)
{
    if (needsRebuild()) layout();
    scrollX_ = std::clamp(scrollX_ - (e.wheelDeltaX + e.wheelDeltaY) * 120.0f, 0.0f, std::max(0.0f, contentWidth() - width() + 12));
    layout();
    repaint();
    return true;
}

float DetailView::instrumentSlotWidth() const
{
    const auto* track = ctx().trackAt(ctx().selectedTrack);
    if (! track || track->kind != model::TrackKind::Midi) return 0;
    return model::instrumentIndex(*track) < 0 ? 142.0f : 0.0f;
}

float DetailView::instrumentSlotX() const
{
    float x = kChainStart - scrollX_;
    for (auto* box : boxes_)
    {
        if (! static_cast<DeviceBox*>(box)->isMidiEffect()) break;
        x += static_cast<DeviceBox*>(box)->preferredWidth() + kDeviceGap;
    }
    return x;
}

void DetailView::paintOverview(SkCanvas& c, const Theme& t, const Rect& rect)
{
    if (ctx().detailTab != DetailTab::Devices || boxes_.empty() || needsRebuild()) return;
    const float total = std::max(1.0f, contentWidth());
    c.save();
    c.clipRect(rect.sk());
    c.translate(rect.x, rect.y);
    c.scale(rect.w / total, rect.h / std::max(1.0f, height() - 6));
    c.translate(scrollX_ - kChainStart, -3);
    for (auto* box : boxes_) box->paintTree(c, t);
    c.restore();
    const float left = std::clamp(scrollX_ / total, 0.0f, 1.0f);
    const float fraction = std::min(1.0f - left, width() / total);
    paint::stroke(c, {rect.x + left * rect.w, rect.y, fraction * rect.w, rect.h}, t.color("ChosenAlternative"), 1.2f);
}

void DetailView::navigateOverview(float fraction)
{
    ctx().detailTab = DetailTab::Devices;
    ctx().detailVisible = true;
    layout();
    scrollX_ = std::clamp(fraction * contentWidth() - width() * 0.5f, 0.0f, std::max(0.0f, contentWidth() - width() + 12));
    layout();
    repaint();
}

void DetailView::cancelDeviceDrag()
{
    if (outsideDrag_ && ctx().browserDrag && ctx().browserDrag->kind == BrowserDrag::Kind::TrackDevice) ctx().browserDrag.reset();
    dragDeviceId_ = dragDestination_ = -1;
    deviceDragging_ = deviceDropAllowed_ = dragReorders_ = outsideDrag_ = false;
    dragLabel_.clear();
}

void DetailView::beginDeviceDrag(int deviceId, float x, float y)
{
    cancelDeviceDrag();
    const auto* track = ctx().trackAt(ctx().selectedTrack);
    if (! track || ctx().recording || ctx().detailTab != DetailTab::Devices) return;
    // Every top-level device can be dragged to another track (UI-7c); only audio effects reorder inside the chain.
    for (const auto& device : track->devices)
        if (device.id == deviceId)
        {
            dragDeviceId_ = deviceId; dragLabel_ = device.displayName;
            dragReorders_ = model::deviceRole(device) == model::DeviceRole::AudioEffect;
            dragStartX_ = dragX_ = x; dragStartY_ = dragY_ = y;
            break;
        }
}

void DetailView::updateDeviceDrag(float x, float y)
{
    if (dragDeviceId_ < 0) return;
    auto& context = ctx();
    const bool ours = context.browserDrag && context.browserDrag->kind == BrowserDrag::Kind::TrackDevice;
    if (outsideDrag_ && ! ours) { cancelDeviceDrag(); repaint(); return; } // Escape or a click cancelled the track drop
    dragX_ = x; dragY_ = y;
    deviceDragging_ |= std::hypot(x - dragStartX_, y - dragStartY_) >= 5;
    if (! deviceDragging_) return;
    // UI-7c: outside the device view the drag becomes a drop on a track (Session column, Arrangement lane or header),
    // shown and dropped by the root like a browser item; back inside it reorders again.
    outsideDrag_ = ! localBounds().contains(x, y);
    if (outsideDrag_ && ! ours)
    {
        BrowserDrag payload;
        payload.kind = BrowserDrag::Kind::TrackDevice;
        payload.label = dragLabel_;
        payload.sourceTrack = context.selectedTrack;
        payload.deviceId = dragDeviceId_;
        if (context.isDeviceSelected(context.selectedTrack, {}, dragDeviceId_))
            payload.deviceIds = context.selectedDeviceIds();
        context.browserDrag = std::move(payload);
    }
    else if (! outsideDrag_ && ours) context.browserDrag.reset();
    updateDeviceDropTarget();
    repaint();
}

bool DetailView::takesChainDrop(const BrowserDrag& payload) const
{
    using K = BrowserDrag::Kind;
    return visible && ctx().detailTab == DetailTab::Devices && ctx().trackAt(ctx().selectedTrack) != nullptr
        && (payload.kind == K::NativeDevice || payload.kind == K::Plugin || payload.kind == K::DevicePreset);
}

int DetailView::chainGapAt(float x) const
{
    // The top-level device whose box centre is right of x (rack chain children shown inline count as their rack's gap).
    for (auto* widget : boxes_)
    {
        const auto* box = static_cast<DeviceBox*>(widget);
        if (box->deviceIndex() >= 0 && x < box->bounds().centreX()) return box->deviceIndex();
    }
    const auto* track = ctx().trackAt(ctx().selectedTrack);
    return track ? (int) track->devices.size() : 0;
}

float DetailView::chainGapX(int gap) const
{
    for (auto* widget : boxes_)
    {
        const auto* box = static_cast<DeviceBox*>(widget);
        if (box->deviceIndex() >= gap) return box->bounds().x - kDeviceGap * 0.5f;
    }
    return kChainStart + chainWidth() - scrollX_ - kDeviceGap * 0.5f;
}

int DetailView::browserInsertIndex(const BrowserDrag& payload, int gap) const
{
    // The same section rule the app applies (model::trackDeviceInsertIndex); a preset goes by the device it is for.
    const auto* track = ctx().trackAt(ctx().selectedTrack);
    if (! track) return gap;
    auto role = model::DeviceRole::Unknown;
    if (payload.kind == BrowserDrag::Kind::NativeDevice)
    {
        if (const auto* entry = model::findCatalogEntry(payload.value)) role = entry->role;
    }
    else if (payload.kind == BrowserDrag::Kind::Plugin)
    {
        role = model::DeviceRole::AudioEffect;
        for (const auto& plugin : ctx().browserPlugins)
            if (plugin.identifier == payload.value && plugin.instrument) role = model::DeviceRole::Instrument;
    }
    else
        for (const auto& preset : ctx().devicePresets)
            if (preset.path == payload.value)
                if (const auto* entry = model::findCatalogEntry(preset.deviceTag)) role = entry->role;
    return model::trackDeviceInsertIndex(*track, role, gap);
}

void DetailView::updateDeviceDropTarget()
{
    deviceDropAllowed_ = false;
    const auto* track = ctx().trackAt(ctx().selectedTrack);
    if (! track || ! ctx().song) return;
    int source = -1;
    for (int i = 0; i < (int) track->devices.size(); ++i) if (track->devices[(size_t) i].id == dragDeviceId_) source = i;
    const int gap = chainGapAt(dragX_);
    insertionX_ = chainGapX(gap);
    dragDestination_ = gap - (source < gap ? 1 : 0);
    if (source >= 0 && dragReorders_ && localBounds().contains(dragX_, dragY_))
        deviceDropAllowed_ = model::canMoveAudioEffect(*ctx().song, ctx().selectedTrack, dragDeviceId_, dragDestination_);
}

void DetailView::endDeviceDrag(float x, float y)
{
    if (dragDeviceId_ < 0) return;
    auto& context = ctx();
    if (outsideDrag_ || ! localBounds().contains(x, y))
    {
        // Released over a track: the root drops the payload right after this (UI-7c); nothing to reorder here.
        cancelDeviceDrag();
        repaint();
        return;
    }
    updateDeviceDrag(x, y);
    model::EditCommand command;
    if (deviceDragging_ && deviceDropAllowed_ && context.song)
        command = model::moveAudioEffect(*context.song, context.selectedTrack, dragDeviceId_, dragDestination_);
    cancelDeviceDrag();
    if (command.apply && context.applyEdit)
    {
        context.applyEdit(std::move(command));
        // The app invalidates children before mutation; simpler test hosts may only update the model.
        builtSong_ = nullptr;
        layout();
    }
    repaint();
}

} // namespace sonora::ui
