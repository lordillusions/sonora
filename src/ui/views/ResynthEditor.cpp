#include "ui/views/ResynthEditor.h"
#include "ui/UiContext.h"
#include "ui/Painter.h"
#include "ui/Controls.h"
#include "ui/views/ProFace.h"
#include "include/core/SkPathBuilder.h"
#include "ui/widgets/Buttons.h"
#include "ui/widgets/Knob.h"
#include "engine/AudioFileFormats.h"
#include <juce_gui_basics/juce_gui_basics.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numbers>

namespace sonora::ui
{
namespace
{
using R = devices::Resynth;
constexpr SkColor accent = 0xff62dbbe;
constexpr SkColor sourceInk = 0xff969fb2;
constexpr Rect sourcePanel{12, 63, 376, 146}, spectrumPanel{401, 63, 422, 146}, cyclePanel{836, 63, 232, 146};
constexpr Rect cycleBounds{848, 96, 208, 86};
constexpr Rect soundPanels[] = {{12, 248, 330, 93}, {350, 248, 251, 93}, {609, 248, 269, 93}, {886, 248, 182, 93}};
constexpr Rect envelopePanels[] = {{12, 248, 522, 93}, {546, 248, 522, 93}};
constexpr Rect motionPanels[] = {{12, 248, 302, 93}, {322, 248, 410, 93}, {740, 248, 328, 93}};

class ResynthDial final : public Knob
{
public:
    using Knob::Knob;
    Rect valueBounds() const override { return {0, height() - 14, width(), 14}; }
    void paint(SkCanvas& canvas, const Theme&) override
    {
        const bool enabled = ! isEnabled || isEnabled();
        const auto& src = source();
        const float v = src.get(), norm = toNorm(v);
        const float radius = std::min(18.0f, (height() - 26) * 0.5f);
        pro::knob(canvas, width() * 0.5f, radius + 1, radius, std::clamp(norm, 0.0f, 1.0f),
                  enabled ? accent : pro::kFaint, src.bipolar, false, false);
        pro::text(canvas, label(), {0, height() - 26, width(), 13}, pro::kDim, 9.5f, Align::Centre, true);
        pro::text(canvas, formatValue(v), valueBounds(), enabled ? pro::kText : pro::kFaint, 10.5f);
    }
};

class ResynthButton final : public TextButton
{
public:
    explicit ResynthButton(std::string label, bool primary = false) : TextButton(std::move(label)), primary_(primary) {}
    void paint(SkCanvas& canvas, const Theme&) override
    {
        const bool enabled = ! isEnabled || isEnabled(), on = enabled && (primary_ || (isOn && isOn()));
        const auto r = localBounds();
        pro::rounded(canvas, r, 5, on ? accent : pro::kRaised);
        if (! on) pro::roundedStroke(canvas, r, 5, pro::kLine, 1);
        pro::text(canvas, label(), r, on ? paint::contrastText(accent) : enabled ? pro::kText : pro::kFaint,
                  std::clamp(r.h * 0.48f, 9.0f, 12.0f), Align::Centre, true);
    }

private:
    bool primary_;
};

void grid(SkCanvas& canvas, Rect r, int columns, int rows)
{
    pro::well(canvas, r);
    for (int i = 1; i < columns; ++i)
    {
        const float x = r.x + r.w * (float) i / (float) columns;
        paint::line(canvas, x, r.y + 4, x, r.bottom() - 4, pro::kLineSoft);
    }
    for (int i = 1; i < rows; ++i)
    {
        const float y = r.y + r.h * (float) i / (float) rows;
        paint::line(canvas, r.x + 3, y, r.right() - 3, y, pro::kLineSoft);
    }
}
std::string number(float value, const char* unit = "", int digits = 1)
{
    char text[48]; std::snprintf(text, sizeof(text), "%.*f%s", digits, (double) value, unit); return text;
}
float level(const model::ResynthFrame& frame, size_t harmonic)
{
    return std::hypot(frame.cosine[harmonic], frame.sine[harmonic]);
}
model::ResynthFrame interpolate(const model::ResynthNote& note, float position)
{
    const float at = position * (float) (note.frames.size() - 1);
    const size_t a = (size_t) at, b = std::min(a + 1, note.frames.size() - 1); const float mix = at - (float) a;
    auto frame = note.frames[a];
    for (size_t h = 0; h < frame.cosine.size(); ++h)
    { frame.cosine[h] = std::lerp(frame.cosine[h], note.frames[b].cosine[h], mix); frame.sine[h] = std::lerp(frame.sine[h], note.frames[b].sine[h], mix); }
    return frame;
}
}
Knob* ResynthEditor::knob(int parameter, int page, Rect bounds, const std::string& label)
{
    const auto& info = processor_->parameters()[(size_t) parameter]; Knob::Source source;
    source.get = [this, parameter] { return processor_->getParameter(parameter); };
    source.set = [this, parameter, integer = info.unit == "int"](float value) {
        if (parameter == R::HybridAmount && (! processor_->model() || processor_->model()->source.empty()
            || std::lround(processor_->getParameter(R::Mode)) != 1)) return;
        processor_->setParameter(parameter, integer ? std::round(value) : value);
    };
    source.minValue = info.minValue; source.maxValue = info.maxValue; source.defaultValue = info.defaultValue;
    source.bipolar = info.minValue < 0; source.logarithmic = info.unit == "Hz" || info.unit == "ms";
    source.format = [this, parameter, unit = info.unit](float value) {
        if (parameter == R::LfoRate && processor_->getParameter(R::LfoSync) > 0.5f) return number(value, " cyc/beat", 2);
        if (unit == "Hz") return value >= 1000 ? number(value / 1000, " kHz", 2) : number(value, " Hz", 1);
        if (unit == "ms") return value >= 1000 ? number(value / 1000, " s", 2) : number(value, " ms", value < 10 ? 1 : 0);
        const auto suffix = unit == "int" ? std::string{} : unit == "%" || unit == "x" || unit.empty() ? unit : " " + unit;
        return number(unit == "%" ? value * 100 : value, suffix.c_str(), unit == "%" || unit == "int" ? 0 : 1);
    };
    auto* control = add<ResynthDial>(label.empty() ? info.name : label, std::move(source));
    control->tooltip = info.name + ": double-click to reset; Shift-drag for fine adjustment.";
    controls_.push_back({control, page, bounds}); if (tag_) tag_(control, parameter); return control;
}
TextButton* ResynthEditor::choice(const std::string& name, int parameter, int value, int page, Rect bounds)
{
    auto* control = add<ResynthButton>(name);
    control->isOn = [this, parameter, value] { return (int) std::lround(processor_->getParameter(parameter)) == value; };
    control->onClick = [this, parameter, value] { processor_->setParameter(parameter, (float) value); repaint(); };
    controls_.push_back({control, page, bounds}); if (tag_) tag_(control, parameter); return control;
}
TextButton* ResynthEditor::toggle(const std::string& name, int parameter, int page, Rect bounds)
{
    auto* control = choice(name, parameter, 1, page, bounds);
    control->onClick = [this, parameter] { processor_->setParameter(parameter, processor_->getParameter(parameter) > 0.5f ? 0 : 1); repaint(); };
    return control;
}
ResynthEditor::ResynthEditor(R* processor, int track, int device, int chain, int child, std::function<void(Widget*, int)> tag)
    : processor_(processor), track_(track), device_(device), chain_(chain), child_(child), tag_(std::move(tag))
{
    if (const auto* model = processor_->model())
    {
        selected_ = std::clamp((int) std::lround(processor_->getParameter(R::Example)) - 1, 0, (int) model->notes.size() - 1);
        for (size_t i = 0; i < model->source.size(); ++i)
        {
            const size_t bin = std::min(lowPeaks_.size() - 1, i * lowPeaks_.size() / model->source.size());
            lowPeaks_[bin] = std::min(lowPeaks_[bin], model->source[i]); highPeaks_[bin] = std::max(highPeaks_[bin], model->source[i]);
        }
    }
    load_ = add<ResynthButton>("Load Audio...", true); load_->onClick = [this] { loadFile(); };
    phrase_ = add<ResynthButton>("Create MIDI"); phrase_->isEnabled = [this] { return processor_->ready(); };
    phrase_->onClick = [this] { const auto action = ctx().createResynthPhrase; if (action) action(track_, device_, chain_, child_); };
    audition_ = add<ResynthButton>("Audition"); audition_->isEnabled = [this] { return processor_->ready(); };
    audition_->isOn = [this] { return auditioning_; };
    audition_->onClick = [this] {
        auditioning_ = ! auditioning_;
        if (const auto* model = processor_->model()) processor_->audition(auditioning_ ? (int) std::lround(model->notes[(size_t) selected_].root) : -1);
    };
    remove_ = add<ResynthButton>("Remove recording");
    remove_->tooltip = "Keep the synthesized sound and MIDI; remove embedded reference audio. Undo restores it.";
    remove_->isEnabled = [this] { return processor_->model() && ! processor_->model()->source.empty() && (bool) ctx().editDevice; };
    remove_->onClick = [this] { removeSource(); };
    for (int mode = 0; mode < 3; ++mode)
    {
        auto* control = choice(mode == 0 ? "Synth" : mode == 1 ? "Hybrid" : "Reference", R::Mode, mode, -1, {762 + (float) mode * 102, 218, 98, 22});
        control->isEnabled = [this, mode] { return mode == 0 || (processor_->model() && ! processor_->model()->source.empty()); };
    }
    for (int page = 0; page < 3; ++page)
    {
        auto* control = add<ResynthButton>(page == 0 ? "Sound" : page == 1 ? "Envelopes" : "Motion & voices");
        control->isOn = [this, page] { return page_ == page; };
        control->onClick = [this, page] { page_ = page; layout(); repaint(); }; tabs_.push_back(control);
    }
    auto* bass = choice("Bass first", R::AnalysisFocus, 0, -1, {452, 218, 90, 22});
    bass->tooltip = "Prefer sustained low notes when analyzing the next sample.";
    auto* wide = choice("Full range", R::AnalysisFocus, 1, -1, {548, 218, 90, 22});
    wide->tooltip = "Analyze the next sample across the full pitch range. Use for an isolated instrument.";
    auto* reset = add<ResynthButton>("Reset spectrum");
    reset->tooltip = "Restore the captured gain of each harmonic.";
    controls_.push_back({reset, -1, {713, 71, 98, 18}});
    reset->onClick = [this] { for (int h = 0; h < model::ResynthFrame::harmonics; ++h) processor_->setParameter(R::Harmonic0 + h, 1); repaint(); };
    auto* automatic = toggle("Auto key map", R::Example, -1, {24, 186, 94, 17});
    automatic->isOn = [this] { return processor_->getParameter(R::Example) < 0.5f; };
    automatic->onClick = [this] { processor_->setParameter(R::Example, processor_->getParameter(R::Example) < 0.5f ? (float) (selected_ + 1) : 0); repaint(); };
    const auto dials = [this](int page, Rect r, std::initializer_list<std::pair<int, const char*>> parameters) {
        const float width = r.w / (float) parameters.size();
        for (const auto& [parameter, label] : parameters)
        {
            knob(parameter, page, {r.x, r.y, width, r.h}, label);
            r.x += width;
        }
    };
    dials(0, {19, 277, 316, 58}, {{R::Fundamental, "Fund."}, {R::OddLevel, "Odd"}, {R::EvenLevel, "Even"},
        {R::SpectralTilt, "Tilt"}, {R::PartialCount, "Partials"}, {R::SubLevel, "Sub"}});
    dials(0, {356, 277, 239, 58}, {{R::Noise, "Amount"}, {R::NoiseLow, "Low"}, {R::NoiseMid, "Mid"},
        {R::NoiseHigh, "High"}, {R::NoiseAir, "Air"}});
    auto* dry = add<ResynthButton>("Dry bass");
    dry->tooltip = "Use harmonic synthesis, mute noise and the recorded attack, and set a 30 ms release.";
    dry->onClick = [this] {
        processor_->setParameter(R::Mode, 0); processor_->setParameter(R::Noise, 0);
        processor_->setParameter(R::HybridAmount, 0); processor_->setParameter(R::Release, 30); repaint();
    };
    controls_.push_back({dry, 0, {529, 253, 62, 18}});
    toggle("Filter", R::FilterOn, 0, {620, 253, 56, 18});
    const char* filters[] = {"LP", "HP", "BP", "Notch"};
    for (int i = 0; i < 4; ++i) choice(filters[i], R::FilterType, i, 0, {686 + (float) i * 45, 253, 41, 18});
    dials(0, {616, 277, 255, 58}, {{R::Tone, "Cutoff"}, {R::Resonance, "Resonance"}, {R::FilterEnv, "Env"},
        {R::Drive, "Drive"}});
    dials(0, {894, 277, 166, 58}, {{R::Velocity, "Velocity"}, {R::Volume, "Output"}});

    dials(1, {254, 277, 270, 58}, {{R::Attack, "Attack"}, {R::AmpDecay, "Decay"}, {R::AmpSustain, "Sustain"}, {R::Release, "Release"}});
    dials(1, {788, 277, 270, 58}, {{R::FilterAttack, "Attack"}, {R::FilterDecay, "Decay"}, {R::FilterSustain, "Sustain"}, {R::FilterRelease, "Release"}});

    const char* scans[] = {"Evolve / hold", "Loop", "Freeze"};
    for (int i = 0; i < 3; ++i) choice(scans[i], R::ScanMode, i, 2, {116 + (float) i * 62, 253, 58, 18});
    dials(2, {20, 277, 181, 58}, {{R::TimbreStart, "Start"}, {R::Sustain, "End / hold"}, {R::Movement, "Speed"}});
    toggle("Pitch contour", R::PitchMotion, 2, {211, 297, 94, 21});
    const char* shapes[] = {"Sine", "Tri", "Down", "Up", "Pulse", "Random"};
    for (int i = 0; i < 6; ++i) choice(shapes[i], R::LfoShape, i, 2, {395 + (float) i * 53, 253, 50, 18});
    const char* destinations[] = {"Pitch", "Scan", "Cutoff", "Amp", "Pan"};
    for (int i = 0; i < 5; ++i) choice(destinations[i], R::LfoDestination, i, 2, {468 + (float) i * 49, 283, 46, 18});
    dials(2, {329, 277, 132, 58}, {{R::LfoRate, "Rate"}, {R::LfoDepth, "Depth"}});
    toggle("Tempo sync", R::LfoSync, 2, {468, 308, 92, 20});
    const char* voices[] = {"Mono", "Legato", "Poly 8"};
    for (int i = 0; i < 3; ++i) choice(voices[i], R::PlayMode, i, 2, {872 + (float) i * 61, 253, 57, 18});
    dials(2, {747, 277, 231, 58}, {{R::Glide, "Glide"}, {R::BendRange, "Bend"}, {R::RootOffset, "Root adjust"}});
    auto* attack = knob(R::HybridAmount, 2, {982, 277, 78, 58}, "Sampled attack");
    attack->isEnabled = [this] { return std::lround(processor_->getParameter(R::Mode)) == 1
        && processor_->model() && ! processor_->model()->source.empty(); };
}
ResynthEditor::~ResynthEditor() { processor_->audition(-1); }
void ResynthEditor::layout()
{
    load_->setBounds({728, 17, 112, 28}); phrase_->setBounds({848, 17, 108, 28}); audition_->setBounds({964, 17, 104, 28});
    remove_->setBounds({264, 71, 112, 18});
    for (size_t i = 0; i < tabs_.size(); ++i) tabs_[i]->setBounds({12 + (float) i * 117, 218, 111, 22});
    for (auto& control : controls_) { control.widget->visible = control.page < 0 || control.page == page_; control.widget->setBounds(control.bounds); }
}
void ResynthEditor::tick()
{
    bool dirty = false;
    if (const auto* model = processor_->model())
    {
        const int active = processor_->activeExample(), previous = selected_;
        const float position = processor_->playhead();
        const int example = (int) std::lround(processor_->getParameter(R::Example));
        if (drag_ < 0 && (example > 0 || active >= 0))
            selected_ = std::clamp(example > 0 ? example - 1 : active, 0, (int) model->notes.size() - 1);
        dirty = active != active_ || std::abs(position - position_) > 1e-6f || selected_ != previous;
        active_ = active;
        position_ = position;
    }
    for (size_t i = 0; i < displayedParameters_.size(); ++i)
    {
        const float value = processor_->getParameter((int) i);
        dirty |= std::abs(displayedParameters_[i] - value) > 1e-6f;
        displayedParameters_[i] = value;
    }
    if (dirty) repaint();
}

void ResynthEditor::envelope(SkCanvas& canvas, Rect r, int attack, int decay, int sustain, int release)
{
    grid(canvas, r, 4, 2);
    r = r.reduced(5, 5);
    const float a = std::sqrt(processor_->getParameter(attack)), d = std::sqrt(processor_->getParameter(decay));
    const float s = processor_->getParameter(sustain), rel = std::sqrt(processor_->getParameter(release));
    const float sum = a + d + rel + 35, x1 = r.x + r.w * a / sum, x2 = x1 + r.w * d / sum, x3 = x2 + r.w * 35 / sum;
    const SkPoint points[] = {{r.x, r.bottom()}, {x1, r.y}, {x2, r.bottom() - s * r.h}, {x3, r.bottom() - s * r.h}, {r.right(), r.bottom()}};
    SkPathBuilder curve;
    curve.moveTo(points[0]);
    for (int i = 1; i < 5; ++i) curve.lineTo(points[i]);
    canvas.drawPath(curve.detach(), pro::stroke(accent, 1.5f));
}

void ResynthEditor::paint(SkCanvas& canvas, const Theme&)
{
    pro::rounded(canvas, localBounds(), 6, pro::kBackground);
    pro::wordmark(canvas, "Resynth", 16, 7, 28, accent, {});
    const auto* model = processor_->model();
    const bool sourceFree = model && model->source.empty();
    const auto panel = [&](Rect bounds, const char* label) {
        pro::panel(canvas, bounds);
        pro::sectionTitle(canvas, label, bounds.x + 12, bounds.y + 8, accent);
    };
    panel(sourcePanel, sourceFree ? "MODELED NOTES" : "SOURCE");
    panel(spectrumPanel, "HARMONIC SPECTRUM");
    panel(cyclePanel, "SYNTH WAVEFORM");
    const auto wave = waveformBounds(), spectrum = spectrumBounds();
    grid(canvas, wave, 8, 4);
    grid(canvas, spectrum, 8, 4);
    grid(canvas, cycleBounds, 4, 4);
    paint::line(canvas, 12, 54, 1068, 54, pro::kLine);
    paint::line(canvas, 12, 345, 1068, 345, pro::kLine);
    pro::text(canvas, "Next import", {372, 218, 74, 22}, pro::kDim, 10, Align::Right);
    if (page_ == 0)
    {
        panel(soundPanels[0], "HARMONICS"); panel(soundPanels[1], "MODELED NOISE");
        pro::panel(canvas, soundPanels[2]); panel(soundPanels[3], "AMPLIFIER");
    }
    else if (page_ == 1)
    {
        panel(envelopePanels[0], "AMPLIFIER ENVELOPE"); panel(envelopePanels[1], "FILTER ENVELOPE");
        envelope(canvas, {24, 278, 216, 52}, R::Attack, R::AmpDecay, R::AmpSustain, R::Release);
        envelope(canvas, {558, 278, 216, 52}, R::FilterAttack, R::FilterDecay, R::FilterSustain, R::FilterRelease);
    }
    else
    {
        panel(motionPanels[0], "TIMBRE SCAN"); panel(motionPanels[1], "LFO"); panel(motionPanels[2], "VOICES");
    }

    const auto mode = std::lround(processor_->getParameter(R::Mode));
    const char* help = mode == 2 ? "Reference plays the recorded region." : mode == 1
        ? "Hybrid blends the recorded attack into the synthesized note."
        : "Synth plays the fitted harmonics. Modeled noise is optional.";
    const int hovered = harmonicAt(hoverX_, hoverY_);
    if (hovered >= 0 && model) help = "Drag a partial to adjust its gain. Double-click to reset it.";
    else if (wave.contains(hoverX_, hoverY_) && model) help = "Click a note to select it. Drag either edge inward to trim.";
    pro::text(canvas, help, {16, 347, 1048, 18}, pro::kDim, 11, Align::Left);

    if (! model)
    {
        pro::text(canvas, "Drop a bass or melody sample", wave, pro::kText, 13, Align::Centre, true);
        pro::text(canvas, "Load a sample to begin", {168, 12, 544, 33}, pro::kDim, 13, Align::Left);
        return;
    }

    const auto& note = model->notes[(size_t) selected_];
    const auto noteLabel = [](float root) {
        return juce::MidiMessage::getMidiNoteName((int) std::lround(root), true, true, 3).toStdString();
    };
    pro::text(canvas, model->name, {168, 10, 544, 22}, pro::kText, 14, Align::Left, true);
    const auto details = noteLabel(note.root) + "   /   " + number(440.0f * std::exp2((note.root - 69) / 12), " Hz")
        + "   /   " + std::to_string(model->notes.size()) + (model->notes.size() == 1 ? " note" : " notes");
    pro::text(canvas, details, {168, 32, 544, 16}, pro::kDim, 11, Align::Left);
    const auto frame = interpolate(note, active_ == selected_ ? position_ : std::min(note.sustain / (note.end - note.start), 1.0f));
    float maximum = 0.001f;
    for (size_t h = 0; h < frame.cosine.size(); ++h) maximum = std::max(maximum, level(frame, h));
    const float barWidth = spectrum.w / model::ResynthFrame::harmonics;
    const auto heightFor = [maximum](float magnitude) {
        return std::clamp((20 * std::log10(std::max(1e-8f, magnitude) / maximum) + 62) / 65, 0.0f, 1.0f);
    };
    std::array<float, model::ResynthFrame::harmonics> gains{};
    for (int h = 0; h < model::ResynthFrame::harmonics; ++h)
    {
        gains[(size_t) h] = processor_->harmonicGain(h + 1);
        const float magnitude = level(frame, (size_t) h);
        const float original = heightFor(magnitude) * spectrum.h;
        const float changed = heightFor(magnitude * gains[(size_t) h]) * spectrum.h;
        const float x = spectrum.x + (float) h * barWidth;
        if (original > 0) paint::fill(canvas, {x + 1, spectrum.bottom() - original, barWidth - 1.7f, original}, sourceInk);
        if (changed > 0) paint::fill(canvas, {x + 1, spectrum.bottom() - changed, barWidth - 1.7f, changed}, h == hovered ? pro::kText : accent);
        if (h % 12 == 0 && hovered < 0)
            pro::text(canvas, std::to_string(h + 1), {x, 185, 22, 17}, pro::kDim, 9, Align::Left);
    }
    if (hovered >= 0)
        pro::text(canvas, "Harmonic " + std::to_string(hovered + 1) + "   " + number(processor_->getParameter(R::Harmonic0 + hovered) * 100, "%", 0),
                  {413, 185, 398, 17}, pro::kText, 10, Align::Left);

    std::array<float, 256> cycle{};
    float peak = 0.001f;
    for (size_t x = 0; x < cycle.size(); ++x)
    {
        const double angle = 2 * std::numbers::pi * (double) x / (double) (cycle.size() - 1);
        const double cosine = std::cos(angle), sine = std::sin(angle);
        double sample = 0, c = cosine, s = sine;
        for (int h = 0; h < model::ResynthFrame::harmonics; ++h)
        {
            sample += gains[(size_t) h] * (frame.cosine[(size_t) h] * c + frame.sine[(size_t) h] * s);
            const double next = c * cosine - s * sine;
            s = s * cosine + c * sine;
            c = next;
        }
        cycle[x] = (float) sample;
        peak = std::max(peak, std::abs(cycle[x]));
    }
    SkPathBuilder curve;
    for (size_t x = 0; x < cycle.size(); ++x)
    {
        const float px = cycleBounds.x + (float) x / (float) (cycle.size() - 1) * cycleBounds.w;
        const float py = cycleBounds.centreY() - cycle[x] / peak * cycleBounds.h * 0.41f;
        if (x == 0) curve.moveTo(px, py); else curve.lineTo(px, py);
    }
    canvas.drawPath(curve.detach(), pro::stroke(accent, 1.8f));
    pro::text(canvas, "One cycle", {848, 185, 208, 17}, pro::kDim, 10, Align::Left);

    const float seconds = (float) model->duration();
    const auto timeX = [&](float t) { return wave.x + t / seconds * wave.w; };
    canvas.save();
    canvas.clipRect(SkRect::MakeXYWH(wave.x, wave.y, wave.w, wave.h));
    for (size_t i = 0; i < model->notes.size(); ++i)
    {
        const auto& region = model->notes[i];
        const Rect box{timeX(region.start), wave.y, timeX(region.end) - timeX(region.start), wave.h};
        paint::fill(canvas, box, paint::withAlpha(accent, (int) i == selected_ ? 36 : 15));
        if (box.w >= 24) pro::text(canvas, noteLabel(region.root), {box.x + 3, box.y + 2, box.w - 6, 14}, pro::kText, 9, Align::Left, true);
        if (sourceFree)
        {
            for (size_t f = 0; f < region.frames.size(); ++f)
            {
                const float magnitude = std::sqrt(std::min(1.0f, level(region.frames[f], 0)));
                const float x = box.x + box.w * (float) f / (float) region.frames.size();
                paint::line(canvas, x, box.bottom(), x, box.bottom() - magnitude * 56, sourceInk,
                    std::max(1.0f, box.w / (float) region.frames.size() - 1));
            }
        }
    }
    if (! sourceFree) pro::waveform(canvas, lowPeaks_.data(), highPeaks_.data(), (int) lowPeaks_.size(), wave, sourceInk, 0.85f);
    const float start = drag_ >= 0 && drag_ < 2 ? boundaryStart_ : note.start;
    const float end = drag_ >= 0 && drag_ < 2 ? boundaryEnd_ : note.end;
    for (float at : {start, end})
    {
        const float x = std::clamp(timeX(at), wave.x + 1, wave.right() - 1);
        paint::line(canvas, x, wave.y, x, wave.bottom(), accent, 1.4f);
        pro::rounded(canvas, {x - 2.5f, wave.y + 17, 5, 12}, 1.5f, accent);
    }
    if (active_ == selected_)
    {
        const float x = timeX(std::lerp(note.start, note.end, position_));
        paint::line(canvas, x, wave.y, x, wave.bottom(), pro::kText);
    }
    canvas.restore();
    pro::text(canvas, std::to_string(selected_ + 1) + " / " + std::to_string(model->notes.size()) + "   " + number(seconds, " s"),
              {128, 186, 248, 17}, pro::kDim, 10, Align::Right);
}
int ResynthEditor::harmonicAt(float x, float y) const
{
    const auto r = spectrumBounds();
    return r.contains(x, y) ? std::clamp((int) ((x - r.x) / r.w * model::ResynthFrame::harmonics),
        0, model::ResynthFrame::harmonics - 1) : -1;
}
void ResynthEditor::mouseMove(const MouseEvent& event)
{
    hoverX_ = event.x; hoverY_ = event.y;
    repaint();
}
void ResynthEditor::mouseExit()
{
    hoverX_ = hoverY_ = -1;
    repaint();
}
void ResynthEditor::mouseDown(const MouseEvent& event)
{
    if (event.right) return;
    if (const int harmonic = harmonicAt(event.x, event.y); harmonic >= 0 && processor_->ready())
    {
        harmonic_ = harmonic;
        harmonicStart_ = processor_->getParameter(R::Harmonic0 + harmonic_); dragY_ = event.y; drag_ = 2;
        if (event.alt) processor_->setParameter(R::Harmonic0 + harmonic_, 1);
        repaint(); return;
    }
    const auto* model = processor_->model(); if (! model || ! waveformBounds().contains(event.x, event.y)) return;
    const auto r = waveformBounds(); const float seconds = (float) model->duration();
    const float at = (event.x - r.x) / r.w * seconds; const auto& selected = model->notes[(size_t) selected_];
    boundaryStart_ = selected.start; boundaryEnd_ = selected.end;
    if (std::abs(at - selected.start) / seconds * r.w < 6) drag_ = 0;
    else if (std::abs(at - selected.end) / seconds * r.w < 6) drag_ = 1;
    else for (size_t i = 0; i < model->notes.size(); ++i)
    {
        const auto& note = model->notes[i];
        if (at < note.start || at > note.end) continue;
        selected_ = (int) i;
        processor_->setParameter(R::Example, (float) (i + 1));
        if (auditioning_) processor_->audition((int) std::lround(note.root));
        break;
    }
    repaint();
}
void ResynthEditor::mouseDrag(const MouseEvent& event)
{
    if (event.right || drag_ < 0) return;
    if (drag_ == 2) { processor_->setParameter(R::Harmonic0 + harmonic_, harmonicStart_ + (dragY_ - event.y) * (event.shift ? 0.002f : 0.02f)); repaint(); return; }
    const auto* model = processor_->model(); if (! model) return;
    const auto& note = model->notes[(size_t) selected_];
    const float at = (event.x - waveformBounds().x) / waveformBounds().w * (float) model->duration();
    if (drag_ == 0) boundaryStart_ = std::clamp(at, note.start, boundaryEnd_ - 0.02f);
    else boundaryEnd_ = std::clamp(at, boundaryStart_ + 0.02f, note.end);
    repaint();
}
void ResynthEditor::mouseUp(const MouseEvent& event)
{
    if (event.right || drag_ < 0) return;
    const int drag = drag_; drag_ = -1; if (drag < 2) editBoundary(boundaryStart_, boundaryEnd_);
}
void ResynthEditor::mouseDoubleClick(const MouseEvent& event)
{
    if (const int harmonic = harmonicAt(event.x, event.y); harmonic >= 0 && processor_->ready())
        processor_->setParameter(R::Harmonic0 + harmonic, 1);
    repaint();
}
void ResynthEditor::editBoundary(float start, float end)
{
    if (std::abs(start - processor_->model()->notes[(size_t) selected_].start) < 0.0001f
        && std::abs(end - processor_->model()->notes[(size_t) selected_].end) < 0.0001f) return;
    const auto edit = ctx().editDevice; const int chain = chain_, child = child_, selected = selected_;
    if (! edit) return;
    // Structural edits may destroy this editor; capture values and perform no member access afterward.
    edit(track_, device_, [chain, child, selected, start, end](model::Device& root) {
        auto* device = &root;
        if (chain >= 0)
        {
            if ((size_t) chain >= root.chains.size() || child < 0 || (size_t) child >= root.chains[(size_t) chain].devices.size()) return;
            device = &root.chains[(size_t) chain].devices[(size_t) child];
        }
        if (! device->nativeContent) return;
        std::string error; const auto loaded = model::decodeResynth(*device->nativeContent, error); if (! loaded) return;
        auto changed = *loaded; if (! model::trimResynthNote(changed, selected, start, end)) return;
        const auto content = model::encodeResynth(changed, error); if (! content) return;
        device->nativeContent = content; device->nativeContentEdited = true; if (chain >= 0) root.chainsEdited = true;
    }, "Trim Resynth Note");
}
void ResynthEditor::removeSource()
{
    const auto edit = ctx().editDevice; const int chain = chain_, child = child_; if (! edit) return;
    edit(track_, device_, [chain, child](model::Device& root) {
        auto* device = &root;
        if (chain >= 0)
        {
            if ((size_t) chain >= root.chains.size() || child < 0 || (size_t) child >= root.chains[(size_t) chain].devices.size()) return;
            device = &root.chains[(size_t) chain].devices[(size_t) child];
        }
        if (! device->nativeContent) return;
        std::string error; const auto loaded = model::decodeResynth(*device->nativeContent, error); if (! loaded) return;
        auto changed = *loaded; model::removeResynthSource(changed);
        const auto content = model::encodeResynth(changed, error); if (! content) return;
        device->nativeContent = content; device->nativeContentEdited = true;
        for (auto& parameter : device->parameters) if (parameter.path == "Mode") parameter.value = 0;
        if (chain >= 0) root.chainsEdited = true;
    }, "Remove Resynth Recording");
}
bool ResynthEditor::browserDrop(const BrowserDrag& payload, const MouseEvent&)
{
    if (payload.kind != BrowserDrag::Kind::Sample || payload.files.size() > 1 || ! ctx().importResynth) return false;
    import(payload.value); return true;
}
void ResynthEditor::import(const std::string& path)
{
    const auto action = ctx().importResynth; if (action) action(track_, device_, path, chain_, child_);
}
void ResynthEditor::loadFile()
{
    auto chooser = std::make_shared<juce::FileChooser>("Load a Sample into Sonora Resynth", juce::File(), engine::audioFileWildcard());
    chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [this, chooser, alive = std::weak_ptr<int>(chooserLifetime_)](const juce::FileChooser& result) {
            if (! alive.expired() && result.getResult().existsAsFile()) import(result.getResult().getFullPathName().toStdString());
        });
}
} // namespace sonora::ui
