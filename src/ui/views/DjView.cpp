#include "ui/views/DjView.h"
#include "engine/AudioFileFormats.h"
#include "ui/Painter.h"
#include "ui/UiContext.h"
#include "core/Privacy.h"
#include "io/als/AlsReader.h"
#include "ui/widgets/Buttons.h"
#include "ui/widgets/Knob.h"
#include <numeric>
#include "include/core/SkPaint.h"
#include <numbers>

namespace sonora::ui
{
namespace
{
using Control = midi::DjControl;
constexpr SkColor colour[]{0xff50dbeb, 0xffffae65};
constexpr float rowH = 42;

class DeckButton final : public TextButton
{
public:
    DeckButton(std::string name, int deck) : TextButton(std::move(name)), deck_(deck) {}
    void paint(SkCanvas& c, const Theme& t) override
    {
        const bool on = isOn && isOn();
        const auto fg = t.color("ControlForeground");
        const auto bg = t.color("SurfaceBackground");
        const auto accent = deck_ >= 0 ? colour[deck_] : t.color("ChosenDefault");
        const bool primary = label() == "Auto Mix";
        const auto fill = on ? accent : primary ? t.color("ControlForeground") : paint::mix(bg, t.color("ControlTextBack"), .7f);
        const auto ink = on || primary ? paint::contrastText(fill) : fg;
        paint::fillRounded(c, localBounds(), 4, fill);
        auto r = localBounds();
        if (label() == "Play")
        {
            auto icon = r.removeFromLeft(20).reduced(6, 7);
            icon.x += 2;
            if (on)
            {
                paint::fill(c, icon.removeFromLeft(3), ink);
                paint::fill(c, icon.removeFromRight(3), ink);
            }
            else paint::playTriangle(c, icon, ink);
            r.removeFromRight(5);
        }
        paint::text(c, label() == "Play" && on ? "Pause" : label(), r, ink, 11, Align::Centre, on || primary);
    }
private:
    int deck_;
};

class DeckDial final : public Knob
{
public:
    DeckDial(const char* title, Source s, int deck) : Knob(title, std::move(s)), title_(title), deck_(deck) {}
    Rect valueBounds() const override { return {0, height() - 15, width(), 15}; }
    void paint(SkCanvas& c, const Theme& t) override
    {
        const float v = source().get(), position = toNorm(v);
        const float x = width() * .5f, y = height() * .5f;
        const float radius = std::min(15.f, std::min(x - 4, y - 15));
        if (radius < 2) return;
        const auto fg = t.color("ControlForeground");
        const auto ring = SkRect::MakeXYWH(x - radius, y - radius, 2 * radius, 2 * radius);
        SkPaint pen;
        pen.setAntiAlias(true);
        pen.setColor(0xff303542);
        c.drawCircle(x, y, radius - 1, pen);
        pen.setStyle(SkPaint::kStroke_Style);
        pen.setStrokeCap(SkPaint::kRound_Cap);
        pen.setStrokeWidth(2.5f);
        pen.setColor(0xff565c69);
        c.drawArc(ring, 135, 270, false, pen);
        const float origin = source().bipolar ? .5f : 0.f;
        pen.setColor(colour[deck_]);
        c.drawArc(ring, 135 + 270 * origin, 270 * (position - origin), false, pen);
        const float a = (135 + 270 * position) * .017453293f;
        pen.setColor(SK_ColorWHITE);
        pen.setStrokeWidth(1.7f);
        c.drawLine(x + std::cos(a) * 3, y + std::sin(a) * 3, x + std::cos(a) * (radius - 3), y + std::sin(a) * (radius - 3), pen);
        paint::text(c, title_, {0, 0, width(), 15}, fg, 10, Align::Centre, true);
        paint::text(c, formatValue(v), valueBounds(), fg, 10, Align::Centre);
    }
private:
    std::string title_;
    int deck_;
};
midi::ControlTarget target(int deck, Control control)
{
    return {midi::ControlTarget::Kind::Dj, deck, 0, static_cast<int>(control), {}};
}

class DjFader final : public Widget
{
public:
    void paint(SkCanvas& c, const Theme& t) override
    {
        if (! ctx().dj) return;
        const float x = 8 + (width() - 16) * static_cast<float>(ctx().dj->status().crossfade);
        const float y = height() / 2;
        paint::fill(c, {6, y - 2, width() - 12, 4}, t.color("ControlContrastFrame"));
        for (int i = 0; i < 9; ++i)
            paint::fill(c, {8 + (width() - 16) * static_cast<float>(i) / 8, y - 6, 1, 12}, t.color("ControlForeground"));
        paint::fill(c, {x - 6, y - 9, 12, 18}, t.color("ControlForeground"));
        paint::fill(c, {x - 1, y - 8, 2, 16}, t.color("ControlBackground"));
    }
    void mouseDown(const MouseEvent& e) override { mouseDrag(e); }
    void mouseDrag(const MouseEvent& e) override
    {
        if (ctx().dj) ctx().dj->crossfade((e.x - 8) / std::max(1.f, width() - 16));
        repaint();
    }
};
std::string formatTime(double s)
{
    const int seconds = std::max(0, static_cast<int>(s));
    return std::to_string(seconds / 60) + (seconds % 60 < 10 ? ":0" : ":") + std::to_string(seconds % 60);
}
std::string bpmText(double bpm)
{
    return bpm > 0 ? juce::String(bpm, 1).toStdString() : "—";
}
}

DjView::DjView()
{
    auto action = [this](int d, Control id, const char* label) {
        auto* b = add<DeckButton>(label, id == Control::Auto || id == Control::Mix ? -1 : d);
        b->midiTarget = target(d, id);
        b->isOn = [this, d, id] { return ctx().dj && engine::DjMixer::value(ctx().dj->status(), d, id) > .5f; };
        b->onClick = [this, d, id] {
            if (ctx().dj) ctx().dj->control(d, id, {.value = 1.f});
            repaint();
        };
        return b;
    };
    for (int d = 0; d < 2; ++d)
    {
        buttons_[d][0] = action(d, Control::Play, "Play");
        buttons_[d][1] = action(d, Control::Cue, "Cue");
        buttons_[d][2] = action(d, Control::Roll, "Roll");
        buttons_[d][2]->tooltip = "Repeat the last half beat while the deck keeps time. Press again to release.";
        const char* labels[]{"Gain", "Low", "Mid", "High", "Filter", "Echo", "Space", "Flange"};
        for (int i = 0; i < 8; ++i)
        {
            const auto id = static_cast<Control>(i);
            const float min = i >= 1 && i <= 4 ? -100.f : 0.f, max = i == 0 ? 125.f : 100.f;
            Knob::Source s;
            s.minValue = min; s.maxValue = max; s.bipolar = min < 0;
            s.defaultValue = i == 0 ? 100.f : 0.f;
            s.format = [](float v) { return std::to_string(juce::roundToInt(v)) + "%"; };
            s.get = [this, d, id, min, max] {
                return ctx().dj ? min + (max - min) * engine::DjMixer::value(ctx().dj->status(), d, id) : 0.f;
            };
            s.set = [this, d, id, min, max](float v) {
                if (ctx().dj) ctx().dj->control(d, id, {.value = (v - min) / (max - min)});
                repaint();
            };
            knobs_[d][i] = add<DeckDial>(labels[i], std::move(s), d);
            knobs_[d][i]->midiTarget = target(d, id);
        }
        knobs_[d][4]->tooltip = "Sweep left for low-pass or right for high-pass";
        knobs_[d][5]->tooltip = "Half-beat echo send";
        knobs_[d][6]->tooltip = "Stereo reverb send";
        knobs_[d][7]->tooltip = "Eight-beat flanger";
    }
    auto_ = action(0, Control::Auto, "Auto Mix");
    mix_ = action(0, Control::Mix, "Mix now");
    fader_ = add<DjFader>();
    fader_->midiTarget = target(0, Control::Crossfade);
    fader_->tooltip = "Move the crossfader to take over from Auto Mix";
    auto button = [this](const char* label, std::function<void()> fn) {
        auto* b = add<DeckButton>(label, -1);
        b->onClick = std::move(fn);
        return b;
    };
    length_ = button("16 bars", [this] {
        auto& mixer = *ctx().dj;
        const auto bars = mixer.status().mixBars;
        mixer.setMixBars(bars == 32 ? 8 : bars * 2);
        static_cast<TextButton*>(length_)->setLabel(std::to_string(mixer.status().mixBars) + " bars");
        repaint();
    });
    length_->tooltip = "Set the preferred overlap to 8, 16 or 32 bars. Short tracks use the longest phrase that fits.";
    mix_->tooltip = "Start a full transition on the next available downbeat";
    energyButton_ = button("Hold energy", [this] {
        energy_ = energy_ == 0 ? 1 : energy_ == 1 ? -1 : 0;
        static_cast<TextButton*>(energyButton_)->setLabel(energy_ > 0 ? "Build energy" : energy_ < 0 ? "Ease down" : "Hold energy");
        const auto s = ctx().dj->status();
        const int next = 1 - s.lead;
        if (suggested_[next] && ! s.fading && ! s.decks[next].playing)
        {
            const int pick = best(s.lead);
            if (pick != loaded_[next]) load(pick, next, true);
        }
        rebuildOrder();
        repaint();
    });
    energyButton_->tooltip = "Change the next song recommendation. Decks loaded by hand keep your choice.";
    files_ = button("+ Files", [this] { pick(false); });
    folder_ = button("+ Folder", [this] { pick(true); });
    set_ = button("+ From set", [this] { fromSet(); });
    set_->tooltip = "Add source audio from this project's Session and Arrangement clips";
    clear_ = button("Clear", [this] { clear(); repaint(); });
}

DjView::~DjView()
{
    for (auto& b : batches_) b->cancel = true;
    rows_.clear();
}

void DjView::fromSet()
{
    if (! ctx().song) return;
    std::vector<std::string> files;
    std::unordered_set<std::string> seen;
    auto collectClip = [&](const model::Clip& clip) {
        if (clip.kind != model::Clip::Kind::Audio) return;
        const auto path = io::resolveSamplePath(*ctx().song, clip.sample);
        if (! path.empty() && ! paths_.contains(path) && seen.insert(path).second) files.push_back(path);
    };
    for (const auto& track : ctx().song->tracks)
    {
        for (const auto& clip : track.arrangementClips) collectClip(clip);
        for (const auto& slot : track.slots) if (slot.clip) collectClip(*slot.clip);
    }
    if (files.empty()) { notice_ = "No new audio in this set"; repaint(); }
    else enqueue(files);
}

void DjView::pick(bool folder)
{
    using Chooser = juce::FileBrowserComponent;
    picker_ = std::make_unique<juce::FileChooser>(folder ? "Add music folders" : "Add tracks to DJ queue",
        juce::File{}, folder ? "*" : engine::audioFileWildcard());
    picker_->launchAsync(Chooser::openMode | (folder ? Chooser::canSelectDirectories : Chooser::canSelectFiles)
        | Chooser::canSelectMultipleItems, [this](const juce::FileChooser& fc) {
            std::vector<std::string> paths;
            for (const auto& file : fc.getResults()) paths.push_back(file.getFullPathName().toStdString());
            enqueue(paths);
        });
}

void DjView::enqueue(const std::vector<std::string>& paths, int deck)
{
    if (! ctx().dj || paths.empty()) return;
    notice_.clear();
    if (! discovery_) discovery_ = std::make_unique<juce::ThreadPool>(1);
    auto batch = std::make_shared<Batch>();
    batches_.push_back(batch);
    discovery_->addJob([paths, deck, batch]() mutable {
        auto cancelled = [&] { return batch->cancel.load(); };
        auto found = [&](const juce::File& file, bool folder) {
            if (! engine::isAudioFile(file)) return;
            Found item{file, engine::inspectDjFile(file), deck, folder};
            deck = -1;
            std::lock_guard guard(batch->mutex);
            batch->files.push_back(std::move(item));
        };
        for (const auto& path : paths)
        {
            if (cancelled()) break;
            juce::File file(juce::String::fromUTF8(path.c_str()));
            if (file.isDirectory())
                core::walkFolder(file, juce::File::getSpecialLocation(juce::File::userHomeDirectory),
                    [&](const juce::File& child, bool dir) { if (! dir) found(child, true); return true; }, cancelled);
            else found(file, false);
        }
        batch->done = true;
    });
    repaint();
}

bool DjView::collect()
{
    if (batches_.empty()) return false;
    if (! scans_) scans_ = std::make_unique<juce::ThreadPool>(2);
    auto& batch = *batches_.front();
    std::deque<Found> files;
    bool finished = false;
    {
        std::lock_guard guard(batch.mutex);
        while (! batch.files.empty() && files.size() < 128)
        {
            files.push_back(std::move(batch.files.front()));
            batch.files.pop_front();
        }
        finished = batch.files.empty() && batch.done;
    }
    for (auto& item : files)
    {
        if (! paths_.insert(item.file.getFullPathName().toStdString()).second && item.folder) continue;
        const auto job = std::make_shared<Job>();
        const auto file = item.file;
        rows_.push_back({file, std::move(item.format), {}, job});
        scans_->addJob([job, file] {
            if (job.use_count() > 1) job->result = engine::readDjTrack(file, false);
            job->done.store(true);
        });
        int d = item.deck;
        if (d < 0 && loaded_[0] < 0 && ! loads_[0]) d = 0;
        if (d >= 0 && d <= 1) load(static_cast<int>(rows_.size()) - 1, d);
    }
    if (finished)
    {
        batches_.erase(batches_.begin());
        if (rows_.empty()) notice_ = "No supported audio files found";
    }
    return ! files.empty() || finished;
}

bool DjView::loading() const
{
    return ! batches_.empty() || loads_[0] || loads_[1]
        || std::any_of(rows_.begin(), rows_.end(), [](const auto& r) { return r.job != nullptr; });
}
bool DjView::browserDrop(const BrowserDrag& payload, const MouseEvent& e)
{
    if (payload.kind != BrowserDrag::Kind::Sample) return false;
    const int d = e.x < width() / 2 ? 0 : 1;
    enqueue(payload.files.empty() ? std::vector<std::string>{payload.value} : payload.files, e.y < deck_[d].bottom() ? d : -1);
    return true;
}
void DjView::load(int index, int deck, bool suggestion)
{
    if (index < 0 || ! ctx().dj) return;
    const auto status = ctx().dj->status();
    if (status.decks[deck].playing || status.fading)
    {
        notice_ = "Pause the deck before replacing it";
        return;
    }
    if (! decoders_) decoders_ = std::make_unique<juce::ThreadPool>(2);
    suggested_[deck] = suggestion;
    pending_[deck] = index;
    const auto file = rows_[static_cast<size_t>(index)].file;
    const auto job = loads_[deck] = std::make_shared<Job>();
    decoders_->addJob([job, file] {
        if (job.use_count() > 1) job->result = engine::readDjTrack(file, true);
        job->done.store(true);
    });
    notice_.clear();
}
engine::DjAnalysis DjView::targetProfile(int lead) const
{
    const auto* track = ctx().dj->track(lead);
    auto a = track ? track->analysis : engine::DjAnalysis{};
    a.bpm *= ctx().dj->status().decks[lead].speed;
    a.energy = std::clamp(a.energy + energy_ * .17, 0., 1.);
    return a;
}

int DjView::best(int lead) const
{
    const auto profile = targetProfile(lead);
    double highest = -1;
    int index = -1;
    for (size_t i = 0; i < rows_.size(); ++i)
    {
        const auto& row = rows_[i];
        const int j = static_cast<int>(i);
        if (row.played || row.job || row.failed || j == loaded_[lead] || j == pending_[lead]) continue;
        const double score = ctx().dj->track(lead) ? profile.compatibility(row.analysis) : 0;
        if (score > highest) { highest = score; index = j; }
    }
    return index;
}
void DjView::clear()
{
    auto& mixer = *ctx().dj;
    mixer.stop();
    for (int d = 0; d < 2; ++d)
    {
        loads_[d].reset(); pending_[d] = loaded_[d] = -1;
        mixer.load(d, {});
    }
    for (auto& b : batches_) b->cancel = true;
    batches_.clear(); paths_.clear(); order_.clear();
    for (auto& column : columns_) column.clear();
    rows_.clear(); query_.clear(); scroll_[0] = scroll_[1] = 0; notice_.clear();
}
void DjView::tick()
{
    if (! visible || ! ctx().dj) return;
    auto& mixer = *ctx().dj;
    bool changed = collect();
    for (auto& row : rows_)
    {
        if (! row.job || ! row.job->done.load()) continue;
        if (row.job->result) row.analysis = row.job->result->analysis;
        else row.failed = true;
        row.job.reset(); changed = true;
    }
    for (int d = 0; d < 2; ++d)
    {
        if (! loads_[d] || ! loads_[d]->done.load()) continue;
        auto& row = rows_[static_cast<size_t>(pending_[d])];
        if (loads_[d]->result)
        {
            const auto before = mixer.status();
            if (! before.decks[d].playing && ! before.fading)
            {
                mixer.load(d, std::move(loads_[d]->result));
                loaded_[d] = pending_[d]; row.played = false;
            }
        }
        else { row.failed = true; notice_ = "Cannot decode track or over 48 million frames"; }
        pending_[d] = -1; loads_[d].reset(); changed = true;
    }
    const auto status = mixer.status();
    const int lead = status.lead, next = 1 - lead;
    if (loaded_[lead] >= 0 && status.decks[lead].playing) rows_[static_cast<size_t>(loaded_[lead])].played = true;
    if (status.finished >= 0 && loaded_[status.finished] >= 0) rows_[static_cast<size_t>(loaded_[status.finished])].played = true;
    const bool switched = sortedLead_ != loaded_[lead];
    if (changed || switched) rebuildOrder();
    // Rank the first group together, so a fast decoder cannot win over a musically better match.
    const auto end = rows_.begin() + std::min<std::ptrdiff_t>(12, static_cast<std::ptrdiff_t>(rows_.size()));
    const bool ranked = (rows_.size() >= 12 || batches_.empty() || status.finished >= 0) && std::none_of(rows_.begin(), end, [](const auto& row) { return row.job != nullptr; });
    const bool exhausted = status.finished == lead && loaded_[next] >= 0
        && rows_[static_cast<size_t>(loaded_[next])].played;
    if (ranked && ! loads_[next] && loaded_[lead] >= 0 && ! status.decks[next].playing
        && (loaded_[next] < 0 || status.finished == next || (exhausted && status.automatic)))
        load(best(lead), next, true);
    else if (changed && ranked && ! status.mixQueued && suggested_[next] && ! loads_[next] && loaded_[next] >= 0
             && status.plan.duration > 0 && ! status.decks[next].playing
             && status.plan.start - status.decks[lead].seconds > 20)
    {
        // While a large folder is still arriving, only replace an unpinned suggestion
        // when the improvement is substantial and a handoff is not imminent.
        const int candidate = best(lead);
        const auto profile = targetProfile(lead);
        if (candidate >= 0 && profile.compatibility(rows_[static_cast<size_t>(candidate)].analysis)
            > profile.compatibility(rows_[static_cast<size_t>(loaded_[next])].analysis) + 8)
            load(candidate, next, true);
    }
    if (ranked && ! loads_[lead] && loaded_[lead] < 0 && ! rows_.empty() && ! loads_[next])
        load(best(next), lead);
    // A short track can finish before the next decoder. Continue once fresh audio is ready.
    if (status.automatic && status.finished == lead && ! status.decks[next].playing && ! loads_[next] && loaded_[next] >= 0 && ! rows_[static_cast<size_t>(loaded_[next])].played)
        mixer.play(next);
    const bool playing = status.decks[0].playing || status.decks[1].playing;
    if (changed || switched || playing || wasPlaying_ || loads_[0] || loads_[1]) repaint();
    wasPlaying_ = playing;
}

void DjView::layout()
{
    auto area = localBounds();
    auto top = area.removeFromTop(42).reduced(9, 8);
    auto_->setBounds(top.removeFromLeft(78)); top.removeFromLeft(5);
    mix_->setBounds(top.removeFromLeft(70)); top.removeFromLeft(5);
    length_->setBounds(top.removeFromLeft(60)); top.removeFromLeft(12);
    fader_->setBounds(top.removeFromRight(std::min(width() * .21f, 225.f)));
    plan_ = top;
    area.removeFromTop(5);
    const float h = std::clamp(area.h * .51f, 246.f, 378.f);
    auto decks = area.removeFromTop(h);
    area.removeFromTop(5);
    library_ = area.removeFromTop(40);
    auto bar = library_.reduced(9, 8);
    clear_->setBounds(bar.removeFromRight(46)); bar.removeFromRight(6);
    set_->setBounds(bar.removeFromRight(77)); bar.removeFromRight(6);
    folder_->setBounds(bar.removeFromRight(65)); bar.removeFromRight(6);
    files_->setBounds(bar.removeFromRight(55)); bar.removeFromRight(6);
    energyButton_->setBounds(bar.removeFromRight(87)); bar.removeFromRight(12);
    search_ = bar.removeFromRight(std::min(258.f, bar.w * .54f));
    count_ = bar;
    const float w = (decks.w - 6) / 2;
    for (int d = 0; d < 2; ++d)
    {
        auto r = deck_[d] = decks.removeFromLeft(w);
        decks.removeFromLeft(6);
        r.removeFromTop(56);
        auto knobs = r.removeFromBottom(72).reduced(7, 4);
        const float step = (knobs.w - 8) / 8;
        for (int k = 0; k < 8; ++k)
        {
            if (k == 4) knobs.removeFromLeft(8);
            knobs_[d][k]->setBounds(knobs.removeFromLeft(step).reduced(1, 0));
        }
        auto row = r.removeFromBottom(38).reduced(9, 7);
        buttons_[d][0]->setBounds(row.removeFromLeft(61)); row.removeFromLeft(5);
        for (int i = 1; i <= 2; ++i) { buttons_[d][i]->setBounds(row.removeFromLeft(44)); row.removeFromLeft(5); }
        wave_[d] = r;
        auto column = area.removeFromLeft(w);
        area.removeFromLeft(6);
        header_[d] = column.removeFromTop(25);
        queue_[d] = column;
        scroll_[d] = std::min(scroll_[d], std::max(0, static_cast<int>(columns_[d].size()) - static_cast<int>(column.h / rowH)));
    }
}

std::array<Rect, 8> DjView::cells(Rect r) const
{
    std::array<Rect, 8> result{};
    r = r.reduced(8, 0);
    const bool wide = r.w > 412;
    result[7] = r.removeFromRight(46);
    result[6] = r.removeFromRight(38);
    result[5] = r.removeFromRight(wide ? 48.f : 0.f);
    result[4] = r.removeFromRight(46);
    result[3] = r.removeFromRight(44);
    result[2] = r.removeFromRight(wide ? 42.f : 0.f);
    if (r.w > 120) result[1] = r.removeFromRight(48);
    result[0] = r;
    return result;
}

void DjView::rebuildOrder()
{
    const int lead = ctx().dj->status().lead;
    sortedLead_ = loaded_[lead];
    const auto* ref = ctx().dj->track(lead);
    order_.resize(rows_.size());
    std::iota(order_.begin(), order_.end(), 0);
    if (! query_.empty())
    {
        const auto term = juce::String::fromUTF8(query_.c_str());
        std::erase_if(order_, [&](int index) {
            const auto& row = rows_[static_cast<size_t>(index)];
            return ! row.file.getFileName().containsIgnoreCase(term)
                && ! juce::String(row.format.label).containsIgnoreCase(term)
                && ! juce::String(row.analysis.key()).containsIgnoreCase(term);
        });
    }
    const auto profile = targetProfile(lead);
    auto less = [&](int i, int j) {
        const auto& a = rows_[static_cast<size_t>(reverse_ ? j : i)];
        const auto& b = rows_[static_cast<size_t>(reverse_ ? i : j)];
        switch (sort_)
        {
            case 1: return a.file.getFileName().compareNatural(b.file.getFileName()) < 0;
            case 2: return a.format.label < b.format.label;
            case 3: return a.format.duration < b.format.duration;
            case 4: return a.analysis.bpm < b.analysis.bpm;
            case 5: return a.analysis.key() < b.analysis.key();
            case 6: return a.analysis.energy < b.analysis.energy;
            case 7: return ref && profile.compatibility(a.analysis) < profile.compatibility(b.analysis);
            default: return false;
        }
    };
    if (sort_) std::stable_sort(order_.begin(), order_.end(), less);
    for (auto& column : columns_) column.clear();
    // Keep a single catalogue. Each entry appears once, in its loaded deck
    // or in a balanced column. Both load destinations remain accessible.
    for (int d = 0; d < 2; ++d)
        if (loaded_[d] >= 0 && std::find(order_.begin(), order_.end(), loaded_[d]) != order_.end())
            columns_[d].push_back(loaded_[d]);
    for (auto index : order_)
        if (index != loaded_[0] && index != loaded_[1])
            columns_[columns_[0].size() <= columns_[1].size() ? 0 : 1].push_back(index);
    for (int d = 0; d < 2; ++d)
        scroll_[d] = std::clamp(scroll_[d], 0, std::max(0, static_cast<int>(columns_[d].size()) - static_cast<int>(queue_[d].h / rowH)));
}

void DjView::paint(SkCanvas& c, const Theme& t)
{
    const auto bg = t.color("SurfaceBackground"), fg = t.color("ControlForeground");
    const auto field = t.color("ControlBackground"), dark = t.color("RetroDisplayBackground");
    const auto panel = paint::mix(bg, field, .34f);
    const auto dim = paint::mix(fg, bg, .35f);
    paint::fill(c, localBounds(), t.color("Desktop"));
    if (! ctx().dj) return;
    const auto& mixer = *ctx().dj;
    const auto state = mixer.status();
    const auto* ref = mixer.track(state.lead);
    const auto profile = targetProfile(state.lead);
    const auto& p = state.plan;
    const double progress = state.lead ? 1. - state.crossfade : state.crossfade;
    paint::fillRounded(c, {0, 0, width(), 42}, 5, panel);
    std::string plan = state.startPending ? "Waiting for audio…" : "Load tracks to plan your mix";
    if (state.finished >= 0 && p.duration <= 0 && ref)
        plan = state.decks[state.lead].playing ? "Last track  ·  Add more to continue" : "Set finished";
    if (p.duration > 0 && ref)
    {
        const auto& deck = state.decks[state.lead];
        plan = state.lead == 0 ? "A → B    " : "B → A    ";
        plan += p.kickLocked ? "Kick sync" : p.matched ? "Tempo sync" : "Short fade";
        if (p.bars > 0) plan += "  ·  " + std::to_string(p.bars) + (p.bars == 1 ? " bar" : " bars");
        if (state.fading)
        {
            if (p.matched) plan += progress < .12 ? "  ·  Blending" : progress < .44 ? "  ·  Bass" : progress < .67 ? "  ·  Mids" : "  ·  Highs";
            plan += "  ·  " + formatTime((1. - progress) * p.duration);
        }
        else if (state.automatic || state.mixQueued) plan += "  ·  in " + formatTime((p.start - deck.seconds) / deck.speed);
        else plan += "  ·  Ready";
    }
    paint::text(c, notice_.empty() ? plan : notice_, plan_.reduced(3, 0), fg, 12, Align::Left, true);
    paint::fillRounded(c, library_, 4, panel);
    paint::fillRounded(c, search_, 4, searching_ ? field : paint::mix(bg, field, .15f));
    paint::text(c, searching_ ? query_ + "▏" : query_.empty() ? "Search tracks, key or format" : query_,
                search_.reduced(8, 0), query_.empty() && ! searching_ ? dim : fg, 11);
    paint::text(c, "Queue    " + std::to_string(order_.size()) + (loading() ? "    Scanning…" : " tracks"),
                count_, fg, 12, Align::Left, true);
    for (int d = 0; d < 2; ++d)
    {
        const auto& deck = state.decks[d];
        const auto* track = mixer.track(d);
        auto deckArea = deck_[d];
        paint::fillRounded(c, deckArea, 5, panel);
        auto head = deckArea.removeFromTop(56);
        const auto accent = colour[d];
        paint::fillRounded(c, head, 5, paint::mix(dark, accent, .09f));
        paint::fill(c, {head.x, head.bottom() - 5, head.w, 5}, paint::mix(dark, accent, .09f));
        head = head.reduced(10, 7);
        auto badge = head.removeFromLeft(34).reduced(0, 4);
        paint::fillRounded(c, badge, 5, accent);
        paint::text(c, d ? "B" : "A", badge, dark, 20, Align::Centre, true);
        head.removeFromLeft(10);
        const int index = loads_[d] ? pending_[d] : loaded_[d];
        const auto name = index < 0 ? "Empty deck" : rows_[static_cast<size_t>(index)].file.getFileNameWithoutExtension().toStdString();
        if (track && ! loads_[d])
        {
            auto bpm = head.removeFromRight(84);
            paint::text(c, bpmText(track->analysis.bpm * deck.speed), bpm.removeFromTop(26), accent, 22, Align::Right, true);
            paint::text(c, track->analysis.key() + "    ·    BPM", bpm, SK_ColorWHITE, 10, Align::Right);
        }
        paint::text(c, name, head.removeFromTop(24), SK_ColorWHITE, 15, Align::Left, true);
        std::string status = loads_[d] ? "LOADING" : ! track ? "READY" : deck.playing ? "PLAYING" : "CUED";
        if (track && ! loads_[d])
        {
            status += "     " + formatTime(deck.seconds) + "   /   −" + formatTime(track->analysis.duration - deck.seconds);
            if (track->analysis.kicks && head.w > 212) status += "     Kick  " + formatTime(track->analysis.intro);
        }
        paint::text(c, status, head, accent, 10, Align::Left, true);
        auto r = wave_[d];
        paint::fill(c, r, dark);
        auto controls = Rect{r.x, r.bottom(), r.w, 38};
        paint::fill(c, controls, bg);
        controls.removeFromLeft(177);
        auto meter = controls.reduced(9, 0).removeFromTop(6);
        meter.y += 8;
        paint::fillRounded(c, meter, 2, paint::mix(dark, bg, .4f));
        if (deck.playing)
            paint::fillRounded(c, meter.removeFromLeft(meter.w * std::min(1.f, deck.peak)), 2, deck.peak > 1 ? t.color("ChosenAlert") : accent);
        auto indicators = controls.reduced(9, 0).removeFromBottom(19);
        const auto bands = state.fading && p.matched ? state.mix[d]
                                                     : engine::DjMixer::Bands{};
        const float step = indicators.w / 3;
        for (auto [label, value] : {std::pair{"LOW", bands.low}, {"MID", bands.mid}, {"HIGH", bands.high}})
        {
            auto cell = indicators.removeFromLeft(step).reduced(3, 0);
            cell.y -= 2;
            if (step > 58) paint::text(c, label, cell.removeFromLeft(26), fg, 8, Align::Left, true);
            else paint::text(c, std::string(1, label[0]), cell.removeFromLeft(11), fg, 9, Align::Left, true);
            auto bar = cell.reduced(1, 7);
            paint::fillRounded(c, bar, 2, paint::mix(dark, bg, .65f));
            paint::fillRounded(c, bar.removeFromLeft(bar.w * std::min(1.f, value)), 2, state.fading ? accent : dim);
        }
        const float centre = deckArea.centreX();
        paint::fill(c, {centre, r.bottom() + 47, 1, 54}, bg);
        if (! track || loads_[d])
        {
            for (int i = -23; i <= 23; ++i)
            {
                const float a = static_cast<float>(i);
                const float h = 1 + 13 * std::abs(std::cos(.53f * a) * std::cos(.19f * a)) * (1 - std::abs(a) / 24);
                paint::fillRounded(c, {r.centreX() + a * 4, r.centreY() - 12 - h, 2, 2 * h}, 1, paint::withAlpha(accent, 150));
            }
            paint::text(c, loads_[d] ? "Loading…" : "Drop a track from the browser",
                        {r.x, r.centreY() + 10, r.w, 20}, accent, 12, Align::Centre);
            continue;
        }
        const auto& a = track->analysis;
        auto overview = r.removeFromBottom(std::min(32.f, r.h * .27f));
        const double visibleSeconds = a.bpm > 0 ? 480. / a.bpm : 5.;
        const double position = ! deck.playing && d != state.lead && deck.seconds <= 0 && p.kickLocked ? p.entry : deck.seconds;
        const double start = position - visibleSeconds * .24;
        auto drawWave = [&](Rect box, double from, double span, bool detail) {
            const auto xAt = [&](double sec) { return box.x + box.w * static_cast<float>((sec - from) / span); };
            if (detail && a.bpm > 0)
            {
                const double beat = 60. / a.bpm;
                int n = static_cast<int>(std::ceil((from - a.intro) / beat));
                for (; a.intro + n * beat <= from + span; ++n)
                {
                    const float x = xAt(a.intro + n * beat);
                    paint::fill(c, {x, box.y, 1, box.h}, paint::withAlpha(SK_ColorWHITE, n % 4 == 0 ? 105 : 42));
                }
            }
            const float mid = box.centreY(), amp = box.h * .47f;
            for (int i = 0; i < static_cast<int>(box.w); ++i)
            {
                const double seconds = from + i * span / box.w;
                if (seconds < 0 || seconds >= a.duration) continue;
                float peak = 0, bass = 0;
                if (detail)
                {
                    const int count = track->audio.getNumSamples();
                    const int first = static_cast<int>(seconds * track->rate);
                    const int last = std::min(count, first + 1 + static_cast<int>(track->rate * span / box.w));
                    const float* samples = track->audio.getReadPointer(0);
                    const float* right = track->audio.getReadPointer(1);
                    float sum = 0;
                    for (int j = first; j < last; j += std::max(1, (last - first) / 32))
                    {
                        peak = std::max({peak, std::abs(samples[j]), std::abs(right[j])});
                        sum += (samples[j] + right[j]) * .5f;
                    }
                    bass = std::min(peak, std::abs(sum) / 12);
                }
                else
                {
                    const auto peakBin = track->peaks[std::min(track->peaks.size() - 1, static_cast<size_t>(seconds * 2048 / a.duration))];
                    peak = peakBin.level; bass = peakBin.bass;
                }
                const float x = box.x + static_cast<float>(i);
                const float h = std::clamp(amp * std::sqrt(peak), .5f, amp);
                const auto tint = detail ? paint::mix(accent, SK_ColorWHITE, .38f)
                                         : seconds < deck.seconds ? paint::withAlpha(accent, 95) : accent;
                paint::fill(c, {x, mid - h, 1, h * 2}, tint);
                if (detail)
                {
                    const float l = std::min(h, amp * std::sqrt(bass));
                    paint::fill(c, {x, mid - l, 1, l * 2}, paint::mix(accent, dark, .25f));
                }
            }
            if (detail && a.kicks)
            {
                for (auto it = std::lower_bound(a.kicks->begin(), a.kicks->end(), from);
                     it != a.kicks->end() && *it < from + span; ++it)
                    paint::fill(c, {xAt(*it) - 1, box.y + 2, 3, 5}, accent);
            }
            if (! detail && state.plan.duration > 0)
            {
                const float marker = xAt(d == state.lead ? state.plan.start : state.plan.entry);
                const double rate = d == state.lead ? deck.speed : state.plan.speed;
                const float end = std::min(box.right(), marker + box.w * static_cast<float>(state.plan.duration * rate / span));
                paint::fill(c, {marker, box.y, end - marker, box.h}, paint::withAlpha(accent, 45));
                paint::fill(c, {marker, box.y, 2, box.h}, t.color("ChosenDefault"));
            }
            paint::fill(c, {xAt(detail ? position : deck.seconds), box.y, 1, box.h}, SK_ColorWHITE);
        };
        drawWave(r, start, visibleSeconds, true);
        paint::fill(c, overview, paint::mix(dark, field, .11f));
        drawWave(overview, 0, a.duration, false);
    }
    for (int d = 0; d < 2; ++d)
    {
        auto area = queue_[d];
        paint::fill(c, area, paint::mix(panel, field, .27f));
        paint::fill(c, header_[d], bg);
        const auto header = cells(header_[d]);
        const char* titles[]{"Track", "Format", "Time", "BPM", "Key", "Energy", "Fit", "Load"};
        for (size_t i = 0; i < header.size(); ++i)
        {
            if (header[i].w <= 0) continue;
            std::string label = i == 0 ? d ? "B    /    Track" : "A    /    Track" : titles[i];
            if (static_cast<int>(i) + 1 == sort_) label += reverse_ ? " ▼" : " ▲";
            paint::text(c, label, header[i], fg, 10, i == 0 ? Align::Left : Align::Centre, true);
        }
        if (columns_[d].empty())
            paint::text(c, ! query_.empty() ? "No matches" : "Drop tracks or folders here", area, dim, 12, Align::Centre);
        for (int j = scroll_[d]; j < static_cast<int>(columns_[d].size()) && area.h >= rowH; ++j)
        {
            const int index = columns_[d][static_cast<size_t>(j)];
            const auto& row = rows_[static_cast<size_t>(index)];
            const auto& a = row.analysis;
            auto box = area.removeFromTop(rowH);
            const bool loaded = index == loaded_[d];
            if (loaded)
            {
                paint::fill(c, box, paint::mix(panel, colour[d], .3f));
                paint::fill(c, {box.x, box.y, 3, box.h}, colour[d]);
            }
            paint::fill(c, {box.x, box.bottom() - 1, box.w, 1}, paint::withAlpha(dim, 45));
            auto col = cells(box);
            auto title = col[0].reduced(1, 4);
            title.w += col[1].w;
            const auto name = (row.played && ! loaded ? "✓  " : "") + row.file.getFileNameWithoutExtension().toStdString();
            paint::text(c, name, title.removeFromTop(19), fg, 12, Align::Left, true);
            std::string format = row.format.label;
            if (col[2].w <= 0) format = formatTime(row.format.duration) + "   " + format;
            paint::text(c, row.failed ? "Unavailable" : format, title, dim, 10);
            auto text = [&](size_t i, const std::string& s) {
                if (col[i].w > 0) paint::text(c, s, col[i], fg, 11, Align::Centre, i == 3);
            };
            text(2, formatTime(row.format.duration));
            if (! row.failed && ! row.job)
            {
                text(3, bpmText(a.bpm)); text(4, a.key());
                if (col[5].w > 0)
                {
                    auto energy = col[5].reduced(5, 15);
                    for (int k = 0; k < 8; ++k)
                        paint::fillRounded(c, energy.removeFromLeft(4.75f).reduced(.7f, 0), 1, k < juce::roundToInt(a.energy * 8) ? fg : bg);
                }
                if (ref && index != loaded_[state.lead]) text(6, std::to_string(juce::roundToInt(profile.compatibility(a))) + "%");
            }
            else if (row.job) text(3, "…");
            for (int k = 0; k < 2; ++k)
            {
                auto button = col[7].removeFromLeft(23).reduced(1, 10);
                paint::fillRounded(c, button, 4, loaded_[k] == index ? colour[k] : paint::mix(bg, field, .24f));
                paint::text(c, k ? "B" : "A", button, loaded_[k] == index ? SK_ColorBLACK : fg, 10, Align::Centre, true);
            }
        }
    }
}

void DjView::mouseDown(const MouseEvent& e)
{
    if (! ctx().dj) return;
    drag_ = -1;
    dragX_ = e.x;
    searching_ = search_.contains(e.x, e.y);
    for (int d = 0; d < 2; ++d) if (wave_[d].contains(e.x, e.y))
    {
        drag_ = d;
        dragTime_ = ctx().dj->status().decks[d].seconds;
        overview_ = e.y >= wave_[d].bottom() - std::min(32.f, wave_[d].h * .27f);
    }
    const int side = e.x < width() * .5f ? 0 : 1;
    const auto cols = cells(header_[side]);
    for (int i = 1; i <= 7; ++i)
        if (cols[static_cast<size_t>(i - 1)].contains(e.x, e.y))
        {
            reverse_ = sort_ == i ? ! reverse_ : i >= 6;
            sort_ = i; scroll_[0] = scroll_[1] = 0; rebuildOrder();
        }
    if (queue_[side].contains(e.x, e.y) && e.x >= cols[7].x)
    {
        const auto index = static_cast<size_t>(scroll_[side] + static_cast<int>((e.y - queue_[side].y) / rowH));
        if (index < columns_[side].size()) load(columns_[side][index], e.x < cols[7].centreX() ? 0 : 1);
    }
    mouseDrag(e);
    repaint();
}

bool DjView::keyPressed(const KeyEvent& key)
{
    if (! searching_) return false;
    if (key.keyCode == juce::KeyPress::escapeKey) { query_.clear(); searching_ = false; }
    else if (key.keyCode == juce::KeyPress::returnKey) searching_ = false;
    else if (key.keyCode == juce::KeyPress::backspaceKey) paint::popLastCodePoint(query_);
    else if (! key.cmd && ! key.ctrl && key.textChar >= 32 && query_.size() < 128)
        query_ += juce::String::charToString(static_cast<juce::juce_wchar>(key.textChar)).toStdString();
    scroll_[0] = scroll_[1] = 0;
    rebuildOrder();
    repaint();
    return true;
}

void DjView::mouseDoubleClick(const MouseEvent& e)
{
    const int side = e.x < width() * .5f ? 0 : 1;
    if (! ctx().dj || ! queue_[side].contains(e.x, e.y)) return;
    const auto index = static_cast<size_t>(scroll_[side] + static_cast<int>((e.y - queue_[side].y) / rowH));
    if (index < columns_[side].size() && e.x < cells(header_[side])[7].x)
        load(columns_[side][index], side);
}

void DjView::mouseDrag(const MouseEvent& e)
{
    if (drag_ < 0 || ! ctx().dj) return;
    const auto r = wave_[drag_];
    const auto* track = ctx().dj->track(drag_);
    if (! track) return;
    const auto& a = track->analysis;
    const double fraction = (e.x - r.x) / std::max(1.f, r.w);
    if (overview_) ctx().dj->seek(drag_, fraction);
    else
    {
        const double span = a.bpm > 0 ? 480. / a.bpm : 5.;
        if (std::abs(e.x - dragX_) > .5f)
            ctx().dj->seek(drag_, (dragTime_ + (dragX_ - e.x) * span / r.w) / a.duration);
    }
    repaint();
}

bool DjView::mouseWheel(const MouseEvent& e)
{
    const int side = e.x < width() * .5f ? 0 : 1;
    const int limit = std::max(0, static_cast<int>(columns_[side].size()) - static_cast<int>(queue_[side].h / rowH));
    scroll_[side] = std::clamp(scroll_[side] + (e.wheelDeltaY < 0 ? 2 : -2), 0, limit);
    repaint();
    return true;
}
}
