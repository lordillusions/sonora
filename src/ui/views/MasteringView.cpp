#include "ui/views/MasteringView.h"

#include "engine/AudioFileFormats.h"
#include "engine/EngineGraph.h"
#include "engine/Exporter.h"
#include "engine/PeakCache.h"
#include "engine/ClipPlayers.h"
#include "core/TimeUtils.h"
#include "engine/Transport.h"
#include "ui/views/ProFaceWindow.h"
#include "ui/Painter.h"
#include "ui/Locators.h"
#include "ui/ValueEntry.h"
#include "ui/UiContext.h"
#include "ui/MixGain.h"
#include "include/core/SkPixmap.h"
#include "include/core/SkPathBuilder.h"
#include "include/effects/SkGradientShader.h"

namespace sonora::ui
{
namespace
{
using Eq = devices::MasterEq;
using Clip = devices::MasterClipper;
using Limit = devices::MasterLimiter;
using Tone = devices::ToneGroup;
using Profile = engine::MasterProfile;
using Compare = engine::MasterComparison;
using Bus = devices::MasterBus;
using Master = devices::SonoraMaster;
constexpr SkColor screen = 0xff0c131a, mint = 0xff5defce, amber = 0xffffca66, white = 0xffedf3fa, grey = 0xffaabaca;
SkColor bandColor(int b)
{
    constexpr SkColor colours[]{0xff5ce7c8, 0xffbb91ff, 0xffff818e, 0xff66beff, 0xffffa065, 0xff96de65, 0xffff89cd, 0xff73d9f5};
    return colours[b % 8];
}

constexpr const char* names[]{"Low", "Mid", "High"};

template<typename T>
T* find(const UiContext& ui, int track)
{
    if (ui.song && ui.graph && track >= 0 && (size_t) track < ui.graph->nodes.size())
        for (auto* p : ui.graph->nodes[(size_t) track].processorForModelDevice)
            if (auto* d = dynamic_cast<T*>(p)) return d;
    return nullptr;
}

devices::DeviceProcessor* stage(const UiContext& ui, int track, int id)
{
    if (id == 0) return find<Eq>(ui, track);
    if (id == 1) return find<Clip>(ui, track);
    if (id == 2) return find<Limit>(ui, track);
    if (id == 4) return find<Master>(ui, track);
    return find<Bus>(ui, track);
}

void text(SkCanvas& c, Rect r, const std::string& s, SkColor color, float size = 12, Align align = Align::Left, bool bold = false)
{
    paint::text(c, s, r, color, size, align, bold);
}

std::string number(float v, int precision = 1)
{
    if (precision == 1 && std::abs(v) < .05f) return "0.0";
    return v <= -100 ? "—" : precision == 0 ? std::to_string(std::lround(v)) : juce::String(v, precision).toStdString();
}

std::string signedDb(float v) { return (v > .049f ? "+" : "") + number(v) + " dB"; }
float powerDb(float power) { return 10 * std::log10(std::max(1.e-10f, power)); }
float xAt(float hz) { return std::log10(hz / 20.f) / 3.f; }
float hzAt(float x) { return 20 * std::pow(1000.f, std::clamp(x, 0.f, 1.f)); }

Rect cell(Rect r, int i, int n)
{
    const float w = r.w / (float) n;
    return Rect{r.x + w * (float) i, r.y, w, r.h}.reduced(1.5f, 0);
}

float groupGain(const UiContext& ui, int end, int band)
{
    for (int i = 0; i < end; ++i)
        if (auto* t = find<Tone>(ui, i); t && t->getParameter(2 * band) >= .5f)
            return t->getParameter(2 * band + 1);
    return 0;
}

bool available(const UiContext& ui, int i)
{
    const auto* track = ui.trackAt(i);
    return track && ! track->frozen && ! track->deactivated;
}

bool eligibleLink(const UiContext& ui, int i)
{
    if (! ui.song || i < 0 || i >= ui.numTracks() || ! available(ui, i) || find<Tone>(ui, i)
        || ui.trackAt(i)->kind == model::TrackKind::Group) return false;
    auto parent = ui.trackAt(i)->groupId;
    const auto& tracks = ui.song->tracks;
    for (int depth = 0; parent >= 0 && depth < ui.numTracks(); ++depth)
    {
        auto at = std::find_if(tracks.begin(), tracks.end(), [parent](const auto& t) { return t.id == parent; });
        if (at == tracks.end()) break;
        if (find<Tone>(ui, (int) (at - tracks.begin()))) return false;
        parent = at->groupId;
    }
    return true;
}
} // namespace

int MasteringView::mainTrack() const
{
    return ctx().song ? (int) (ctx().song->tracks.size() + ctx().song->returns.size()) : 0;
}

bool MasteringView::editable() const
{
    const auto& x = ctx();
    return x.song && x.graph && ! x.recording && ! x.recordingRequested && ! x.exportOpen && x.collab.canEdit;
}

MasteringView::~MasteringView()
{
    endListen(false);
    if (load_) load_->cancelled = true;
}

void MasteringView::choose()
{
    picker_ = std::make_unique<juce::FileChooser>("Choose a mastering reference", juce::File{}, engine::audioFileWildcard());
    picker_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [this](const juce::FileChooser& fc) {
            const auto path = fc.getResult();
            if (! path.existsAsFile() || ! visible) return;
            if (load_) load_->cancelled = true;
            load_ = std::make_shared<Load>();
            if (! pool_) pool_ = std::make_unique<juce::ThreadPool>(1);
            notice_.clear();
            pool_->addJob([job = load_, path] {
                job->file = engine::MasterReference::read(path, job->cancelled);
                job->done.store(true);
            });
        });
}

void MasteringView::reset()
{
    if (ctx().monitor) ctx().monitor->resetLoudness();
    snapshot_ = {};
    lastFrame_ = 0;
    pixels_.clear();
    clearScan();
    endListen(false);
    spectrogram_.reset();
    freeze_ = false;
}

void MasteringView::start()
{
    if (ctx().referencePlayer) ctx().referencePlayer->active = true;
    page_ = Page::Master;
    ctx().masterCue = -1;
    clipOverview_.clear();
    masterStatus_.clear();
    reviewSection_ = -1;
    bandCardOpen_ = true;
    if (mixSong_ != ctx().song) { mix_ = {}; findings_.clear(); mixScroll_ = 0; }
    tracksPage_ = false;
    const auto* eq = find<Eq>(ctx(), mainTrack());
    detailedBands_ = eq && eq->getParameter(7 * Eq::Stride + Eq::Enabled) >= .5f;
    for (int i = 0; ! detailedBands_ && i < mainTrack(); ++i)
        if (const auto* t = find<Tone>(ctx(), i))
            for (int b = model::broadBands; b < model::toneBands; ++b)
                if (t->getParameter(b * 2) >= .5f) detailedBands_ = true;
    scroll_ = band_ = 0;
    eqSpectrum_.reset();
    notice_.clear();
    reset();
}

void MasteringView::leave()
{
    removeAllChildren();
    boundMaster_ = nullptr;
    face_ = nullptr;
    clearScan();
    endListen(false);
    eqSpectrum_.reset();
    if (ctx().referencePlayer)
    {
        ctx().referencePlayer->selected = false;
        ctx().referencePlayer->active = false;
    }
    if (load_) load_->cancelled = true;
    load_.reset();
    picker_.reset();
    drag_ = {};
    hits_.clear();
}

void MasteringView::layout()
{
    if (editor_) return;
    auto* master = find<Master>(ctx(), mainTrack());
    int index = -1;
    if (master)
    {
        const auto& list = ctx().graph->nodes[(size_t) mainTrack()].processorForModelDevice;
        index = (int) (std::find(list.begin(), list.end(), master) - list.begin());
    }
    if (master != boundMaster_ || index != boundIndex_)
    {
        removeAllChildren();
        face_ = nullptr;
        boundMaster_ = master;
        boundIndex_ = index;
        if (master)
        {
            face_ = add<SonoraMasterFace>(*master);
            wireProFace(*face_, [this] { return &ctx(); }, mainTrack(), index);
        }
    }
    if (! face_) return;
    face_->visible = page_ == Page::Master;
    if (! face_->visible) return;
    auto r = localBounds().reduced(10);
    r.removeFromTop(40);
    r.removeFromBottom(overviewHeight() + 8);
    constexpr auto d = SonoraMasterFace::kFull;
    const float scale = std::min(r.w / d.w, r.h / d.h);
    face_->setBounds({r.centreX() - d.w * scale / 2, r.centreY() - d.h * scale / 2, d.w * scale, d.h * scale});
}

void MasteringView::showPage(Page page)
{
    if (listening_) endListen(false);
    audition(Compare::Direct);
    if (ctx().referencePlayer) ctx().referencePlayer->selected = false;
    if (face_ && face_->assistant().active() && page != Page::Master)
        face_->assistant().cancel(boundMaster_);
    page_ = page;
    tracksPage_ = page == Page::Links;
    if (tracksPage_)
    {
        linkStatus_.clear();
        if (mixCurrent()) suggestLinks(detailedBands_);
        else if (analyzed_) detailedBands_ = whole_;
    }
    drag_ = {};
    graph_ = tracks_ = bandCard_ = {};
    handles_.fill({});
    layout();
    repaint();
}

void MasteringView::updateHistory()
{
    const auto& p = snapshot_.profile;
    if (freeze_ || lastFrame_ == p.frames || p.frames == 0) return;
    lastFrame_ = p.frames;
    if (pixels_.empty()) pixels_.resize(columns * Profile::bins, screen);
    for (int j = 0; j < Profile::bins; ++j)
    {
        auto* row = pixels_.data() + (Profile::bins - 1 - j) * columns;
        std::move(row + 1, row + columns, row);
        const float t = std::clamp((powerDb(p.current[(size_t) j]) + 85) / 80, 0.f, 1.f);
        constexpr SkColor map[]{screen, 0xff243867, 0xff057994, mint, 0xffffc069, 0xffff6957};
        const int i = std::min(4, (int) (t * 5));
        row[columns - 1] = paint::mix(map[i], map[i + 1], t * 5 - (float) i);
    }
    const SkPixmap image(SkImageInfo::Make(columns, Profile::bins, kBGRA_8888_SkColorType, kOpaque_SkAlphaType),
                         pixels_.data(), columns * sizeof(SkColor));
    spectrogram_ = SkImages::RasterFromPixmapCopy(image);
}

void MasteringView::tick()
{
    auto& x = ctx();

    if (editor_)
    {
        if (auto* eq = eqTarget())
        {
            if (! holdEq_)
            {
                eqSpectrum_->update(eq->tap, 1. / 30, showOutput_);
                inputSpectrum_->update(eq->inputTap, 1. / 30, showInput_);
            }
            snapshot_.sampleRate = std::max(8000., eq->tap.sampleRate());
            repaint();
        }
        return;
    }
    if (x.monitor) snapshot_ = x.monitor->snapshot();
    updateHistory();
    if (listening_ && (listeningBank_.lock() != x.controls || structure_ != x.trackStructure() || ! editable()))
        endListen(false);
    if (listening_ && snapshot_.serial > resetSerial_ && x.transport && x.transport->isPlaying())
    {
        const auto frames = snapshot_.profile.audible;
        if (frames > counted_)
        {
            correlationSum_ += (double) (frames - counted_) * snapshot_.correlation;
            counted_ = frames;
        }
        progress_ = std::min(1.f, (float) ((double) snapshot_.profile.audible * 2048 / (6 * snapshot_.sampleRate)));
        if (progress_ >= 1 && snapshot_.integratedLufs > -70) endListen(true);
    }
    if (! x.exportOpen && x.song && ((whole_ && x.masterVersion && scanVersion_ != x.masterVersion())
        || ((! suggestions_.empty() || analyzed_) && structure_ != x.trackStructure())))
    {
        reset();
        masterStatus_.clear();
        if (tracksPage_ && mixCurrent()) suggestLinks(detailedBands_);
    }
    if (x.exportOpen || x.recording || x.recordingRequested) audition(Compare::Direct);
    const auto& measurement = whole_ ? analysis_ : snapshot_;
    trims_ = Compare::matching(measurement.beforeLufs, measurement.integratedLufs,
                               measurement.beforePeakDb, measurement.truePeakDb);
    if (x.monitor) x.monitor->comparison.select(audition_, trims_);
    auto* player = x.referencePlayer;
    if (load_ && load_->done.load())
    {
        if (player && load_->file) { player->install(std::move(load_->file)); matched_ = false; }
        else notice_ = "Use mono/stereo audio up to 48M frames";
        load_.reset();
    }
    if (player && player->file() != shownFile_)
    {
        shownFile_ = player->file();
        useFile_ = shownFile_ != nullptr;
        if (matchedFile_) matched_ = false;
    }
    if (player && player->file())
    {
        const auto& f = *player->file();
        trim_ = match_ && measurement.integratedLufs > -70 && f.lufs > -70
            ? std::clamp(measurement.integratedLufs - f.lufs, -36.f, std::min(12.f, std::max(-36.f, -.2f - f.peak))) : 0;
        player->trimDb = trim_;
        if (x.recording || x.recordingRequested || x.exportOpen) player->selected = false;
    }
    if (x.song && ! x.masterBypassIds.empty())
        std::erase_if(x.masterBypassIds, [&x](int id) {
            const auto& chain = x.song->main.devices;
            return std::none_of(chain.begin(), chain.end(), [id](const auto& d) { return d.id == id; });
        });
    auto* clip = find<Clip>(x, mainTrack());
    auto* bus = find<Bus>(x, mainTrack());
    reduction_[2] = std::max(reduction_[2] - .45f, bus ? bus->reduction.load() : 0.f);
    auto* limit = find<Limit>(x, mainTrack());
    reduction_[0] = std::max(reduction_[0] - .45f, clip ? clip->reduction.load() : 0.f);
    reduction_[1] = std::max(reduction_[1] - .45f, limit ? limit->reduction.load() : 0.f);
    if (auto* master = find<Master>(x, mainTrack()); master && ! master->isBypassed())
    {
        const bool limiting = master->getParameter(master->enableIndex(Master::Max)) >= .5f;
        const bool compressing = master->getParameter(master->enableIndex(Master::Dyn)) >= .5f;
        reduction_[1] = std::max(reduction_[1], limiting ? master->maximizerReduction() : 0.f);
        reduction_[2] = std::max(reduction_[2], compressing ? -master->dynamics().gainReduction(0) : 0.f);
    }
    repaint();
}

void MasteringView::button(SkCanvas& c, Rect r, std::string label, bool on, std::function<void()> action, std::string tip)
{
    paint::fillRounded(c, r, 3, on ? accent : field);
    text(c, r.reduced(2, 0), label, on ? paint::contrastText(accent) : ink, 11, Align::Centre, true);
    hits_.push_back({r, std::move(tip), [fn = std::move(action)](const MouseEvent&) { fn(); }});
}

void MasteringView::seek(double beat)
{
    auto& x = ctx();
    if (! x.transport || x.recording || x.recordingRequested || x.exportOpen) return;
    x.arrangementCursor = x.masterCue = std::max(0., beat);
    x.transport->setPosition(x.masterCue);
    repaint();
}

void MasteringView::buildOverview(double end)
{
    auto& x = ctx();
    overviewEnd_ = end;
    overviewVersion_ = x.masterVersion ? x.masterVersion() : 0;
    clipOverview_.assign(2048, 0);
    retryOverview_ = 0;
    const double step = end / (double) clipOverview_.size();
    const double secondsPerBeat = 60 / std::max(1., x.song->tempo);
    const auto bin = [&](double position) { return (int) std::clamp(position / step, 0., (double) clipOverview_.size() - 1); };
    for (const auto& track : x.song->tracks)
    {
        if (track.deactivated || ! track.mixer.speakerOn) continue;
        for (const auto& clip : track.arrangementClips)
        {
            if (clip.disabled || clip.currentEnd <= clip.currentStart) continue;
            const auto& loop = clip.loop;
            const float gain = (float) track.mixer.volume;
            if (clip.kind == model::Clip::Kind::Midi)
            {
                const double repeat = loop.enabled ? loop.loopEnd - loop.loopStart : 0;
                for (const auto& note : clip.notes)
                {
                    if (! note.enabled || note.velocity <= 0 || note.probability <= 0) continue;
                    const bool repeats = repeat > 0 && note.start >= loop.loopStart && note.start < loop.loopEnd;
                    double at = clip.currentStart + note.start - loop.loopStart - loop.startRelative;
                    if (repeats && at < clip.currentStart) at += std::floor((clip.currentStart - at) / repeat) * repeat;
                    for (; at < clip.currentEnd; at += std::max(step, repeat))
                    {
                        if (at + note.duration > clip.currentStart)
                            for (int i = bin(std::max(at, clip.currentStart)); i <= bin(std::min(clip.currentEnd, at + note.duration)); ++i)
                                clipOverview_[(size_t) i] += gain * note.velocity / 127;
                        if (! repeats) break;
                    }
                }
                continue;
            }
            auto peaks = x.peaks ? x.peaks(clip) : nullptr;
            if (! peaks)
            {
                retryOverview_ = juce::Time::getMillisecondCounterHiRes() + 1500;
                continue;
            }
            const double speed = secondsPerBeat * std::pow(2., (clip.pitchCoarse + .01 * clip.pitchFine) / 12.);
            const auto source = [&](double at) {
                if (clip.warped)
                    return engine::warpBeatsToSeconds(clip.warpMarkers, model::clipContentPosition(at, clip.currentStart,
                        loop.loopStart, loop.loopEnd, loop.startRelative, loop.enabled), secondsPerBeat);
                return model::clipContentPosition((at - clip.currentStart) * speed, 0, loop.loopStart, loop.loopEnd,
                    loop.startRelative, loop.enabled);
            };
            for (int i = bin(clip.currentStart); i <= bin(clip.currentEnd); ++i)
            {
                const auto a = source(std::max(clip.currentStart, i * step));
                const auto b = source(std::min(clip.currentEnd, (i + 1) * step));
                float lo = 0, hi = 0;
                if (peaks->range(a, b > a ? b : a + step * speed, lo, hi))
                    clipOverview_[(size_t) i] += gain * (float) clip.gain * std::max(std::abs(lo), std::abs(hi));
            }
        }
    }
}

void MasteringView::overview(SkCanvas& c, Rect r)
{
    auto& x = ctx();
    if (! x.song || ! x.transport) return;
    const double arrangementEnd = engine::Exporter::arrangementEndBeat(*x.song);
    const bool measured = mixCurrent() && ! mix_.waveform.empty() && mix_.endBeat > 0 && std::abs(arrangementEnd - mix_.endBeat) < 1.e-5;
    const double bar = 4. * std::max(1, x.song->timeSigNumerator) / std::max(1, x.song->timeSigDenominator);
    const double end = measured ? mix_.endBeat : std::max(bar, arrangementEnd);
    if (! measured && (clipOverview_.empty() || std::abs(end - overviewEnd_) > 1.e-6 ||
        (x.masterVersion && overviewVersion_ != x.masterVersion()) ||
        (retryOverview_ > 0 && juce::Time::getMillisecondCounterHiRes() > retryOverview_))) buildOverview(end);
    const auto& peaks = measured ? mix_.waveform : clipOverview_;
    const bool playing = x.transport->isPlaying() || x.transport->isCountingIn();
    const double position = std::max(0., ! playing && x.masterCue >= 0 ? x.masterCue : x.transport->positionBeats());
    paint::fillRounded(c, r, 7, panel);
    r = r.reduced(11, 6);
    auto transport = r.removeFromLeft(112);
    r.removeFromLeft(13);
    button(c, transport.removeFromTop(26), playing ? "Stop" : "Play", true, [this] {
        auto& u = ctx();
        if (! u.transport || u.recording || u.recordingRequested || u.exportOpen) return;
        if (u.transport->isPlaying() || u.transport->isCountingIn()) u.transport->stop();
        else startPlayback(u);
    }, "Play from the marker. Double-click the overview to play immediately.");
    text(c, transport.removeFromTop(23), "Bar " + std::to_string(1 + (int) (position / bar)) + "  ·  " +
        std::to_string(1 + (int) (std::fmod(position, bar) * x.song->timeSigDenominator / 4)), ink, 13, Align::Centre, true);
    if (transport.h >= 16) text(c, transport, x.referencePlayer && x.referencePlayer->selected ? "Reference audio" :
        measured ? "Last mix scan" : "Clip activity", quiet, 10.5f, Align::Centre);
    const auto rail = r;
    const auto ruler = r.removeFromTop(17);
    const auto cursor = rail.x + rail.w * (float) std::clamp(position / end, 0., 1.);
    int stride = 1;
    while (rail.w * bar * stride / end < 44 && stride < (1 << 24)) stride *= 2;
    for (double beat = 0; beat < end; beat += bar * stride)
    {
        const auto px = rail.x + rail.w * (float) (beat / end);
        paint::line(c, px, ruler.bottom() - 3, px, r.bottom(), field);
        if (px + 20 < rail.right())
            text(c, {px + 3, ruler.y, 40, 13}, std::to_string(1 + std::lround(beat / bar)), quiet, 10, Align::Left, true);
    }
    if (reviewSection_ >= 0 && page_ == Page::Mix && (size_t) reviewSection_ < mix_.sections.size())
    {
        const auto& part = mix_.sections[(size_t) reviewSection_];
        paint::fill(c, {r.x + r.w * (float) (part.beat / end), r.y, r.w * (float) ((part.end - part.beat) / end), r.h},
            paint::withAlpha(gold, 50));
    }
    const int sticks = std::max(1, (int) (r.w / 3));
    const float peak = std::max(1.e-6f, *std::max_element(peaks.begin(), peaks.end()));
    for (int i = 0; i < sticks; ++i)
    {
        const size_t first = peaks.size() * (size_t) i / (size_t) sticks;
        const size_t last = std::max(first + 1, peaks.size() * (size_t) (i + 1) / (size_t) sticks);
        float v = 0;
        for (size_t j = first; j < last; ++j) v = std::max(v, peaks[j]);
        const float h = std::max(1.5f, (r.h - 4) * std::sqrt(v / peak));
        const float px = r.x + r.w * (float) i / (float) sticks;
        paint::fillRounded(c, {px, r.centreY() - h / 2, 2, h}, 1, px < cursor ? teal : 0xff819bbd);
    }
    paint::line(c, cursor, ruler.bottom() - 4, cursor, r.bottom(), white, 2);
    paint::fillRounded(c, {cursor - 4, ruler.bottom() - 5, 8, 6}, 2, white);
    hits_.push_back({rail, "Click or drag to cue. Double-click to play from here.", [this, rail, end](const MouseEvent& e) {
        drag_ = [this, rail, end](const MouseEvent& m) { seek(end * std::clamp((m.x - rail.x) / rail.w, 0.f, 1.f)); };
        drag_(e);
        if (e.clicks >= 2 && ctx().transport && ! ctx().transport->isPlaying() && ! ctx().recording &&
            ! ctx().recordingRequested && ! ctx().exportOpen) startPlayback(ctx());
    }});
}

void MasteringView::monitorMenu()
{
    auto* player = ctx().referencePlayer;
    std::vector<std::string> options{"My song at actual level", "My song before mastering (level matched)",
                                    "My song after mastering (level matched)"};
    if (player && player->file()) options.push_back("Reference file   ·   " + player->file()->name);
    menu(options, player && player->selected ? 3 : (int) audition_, [this](int selected) {
        auto& u = ctx();
        if (u.recording || u.recordingRequested || u.exportOpen) return;
        audition(selected == 1 ? Compare::Before : selected == 2 ? Compare::After : Compare::Direct);
        if (u.referencePlayer) u.referencePlayer->selected = selected == 3 && u.referencePlayer->file();
    });
}

void MasteringView::paint(SkCanvas& c, const Theme& t)
{
    base = t.color("SurfaceBackground");
    panel = paint::mix(base, t.color("ControlTextBack"), .48f);
    field = t.color("ControlTextBack");
    ink = t.color("ControlForeground");
    accent = t.color("ChosenDefault");
    quiet = paint::mix(ink, panel, .24f);
    const bool dark = SkColorGetG(ink) > SkColorGetG(panel);
    teal = dark ? mint : 0xff005d57;
    gold = dark ? amber : 0xff794600;
    red = dark ? 0xffffa69b : 0xff991d0b;
    colour[0] = dark ? 0xffa5cdff : 0xff1d4c86;
    colour[1] = teal;
    colour[2] = gold;
    if (! editor_)
    {
        base = 0xff0c1017;
        panel = 0xff171e28;
        field = 0xff273242;
        ink = 0xffeff4fc;
        quiet = 0xffa5b4c8;
        teal = accent = 0xff62e1cc;
        gold = 0xffffc078;
        red = 0xffff8997;
        colour[0] = 0xff87b8ff;
        colour[1] = teal;
        colour[2] = gold;
    }
    auto& x = ctx();
    hits_.clear();
    paint::fill(c, localBounds(), base);
    if (editor_)
    {
        auto editorArea = localBounds().reduced(12);
        if (eqTarget()) plot(c, editorArea);
        else text(c, editorArea, "EQ unavailable", quiet, 14, Align::Centre);
        return;
    }
    const bool wide = width() > 1100;
    auto body = localBounds().reduced(10);
    auto header = body.removeFromTop(29);
    const auto tab = [&](Page page, float w, const char* label, const char* tip) {
        button(c, header.removeFromLeft(w), label, page_ == page, [this, page] {
            if (page != page_) showPage(page);
            else if (page == Page::Mix) reviewSection_ = -1;
        }, tip);
        header.removeFromLeft(5);
    };
    tab(Page::Mix, wide ? 126 : 94, "Mix Check", "Analyze the Arrangement before Main processing");
    tab(Page::Master, wide ? 142 : 116, "Sonora Master", "Edit the mastering processor on Main");
    tab(Page::Links, wide ? 118 : 84, "EQ Links", "Link track EQ controls by frequency");
    tab(Page::Tools, wide ? 175 : 140, "Master EQ & reference", "Edit the separate Main EQ, compare a reference or apply a genre");
    if (header.w >= 478)
        button(c, header.removeFromLeft(112), "Signal flow  ?", false, [this] {
            if (ctx().askChoice) ctx().askChoice("How the mix reaches Main",
                "1. Mix Check measures the tracks with their current effects. It skips Main and the reference. Apply adds a Utility.\n\n"
                "2. EQ Links adjusts only linked tracks. Scan again to measure those changes. Both mixing steps are optional.\n\n"
                "3. Master EQ and Sonora Master are separate processors on Main. Their effects add up. Closing this view keeps both. Bypass keeps the settings. Deleting a device in Main removes it.\n\n"
                "Use Clear Mix Check edits or Unlink all independently. Undo each batch with ⌘Z.",
                {"Got it"}, 0, 0, [](int) {});
        });
    overview(c, body.removeFromBottom(overviewHeight()));
    body.removeFromBottom(8);
    body.removeFromTop(11);
    if (page_ == Page::Mix)
    {
        button(c, header.removeFromRight(164), mix_.tracks.empty() ? "Scan " + std::to_string(mainTrack()) + " channels" : "Scan again",
            true, [this] { scanMix(); }, "Measure every channel in one pass. No edits are applied.");
        const int count = deviceCount(engine::MixCleanup::Utilities);
        if (count)
        {
            header.removeFromRight(6);
            button(c, header.removeFromRight(170), "Clear Mix Check edits (" + std::to_string(count) + ")", false,
                [this] { confirmCleanup(engine::MixCleanup::Utilities); }, "Remove the Mix Check Utilities and their automation. Keeps EQ Links and Main.");
        }
        mixCheck(c, body);
        return;
    }
    if (page_ == Page::Links)
    {
        groups(c, body);
        return;
    }
    button(c, header.removeFromRight(92), "Export WAV…", false, [this] {
        if (! editable()) return;
        auto& u = ctx();
        u.exportSettings = {};
        u.openExportPanel();
    }, "Review a stereo 24-bit WAV of Main, with normalization off");
    header.removeFromRight(6);
    if (page_ == Page::Master)
    {
        if (boundMaster_)
        {
            button(c, header.removeFromRight(139), boundMaster_->isBypassed() ? "Main • Bypassed" : "Main • Master on",
                ! boundMaster_->isBypassed(), [this] {
                    if (auto* m = find<Master>(ctx(), mainTrack()); m && editable())
                    {
                        m->setBypassed(! m->isBypassed());
                        invalidateScan();
                    }
                }, "Bypass or enable the actual Sonora Master on Main. This keeps the insert and its settings.");
            if (header.w > 285) text(c, header.reduced(12, 0), "Editing Main directly   ·   Bypass keeps settings", quiet, 12, Align::Right);
            return;
        }
        auto r = body.reduced(std::max(0.f, (body.w - 930) / 2), std::max(0.f, (body.h - 380) / 2));
        text(c, r.removeFromTop(50), "Main output", ink, 28, Align::Left, true);
        text(c, r.removeFromTop(44), std::to_string(mainTrack()) + " channels    /    " +
            std::to_string(x.song ? x.song->main.devices.size() : 0) + " existing Main devices", quiet, 14);
        for (int i = 0; i < 2; ++i)
        {
            auto box = cell(r, i, 2).reduced(5, 6);
            paint::fillRounded(c, box, 10, panel);
            box = box.reduced(23);
            text(c, box.removeFromTop(32), i ? "02     MASTER" : "01     MIX", i ? teal : colour[0], 12, Align::Left, true);
            text(c, box.removeFromTop(52), i ? "Sonora Master" : "Check the mix", ink, 22, Align::Left, true);
            text(c, box.removeFromTop(24), i ? "Add the nine-module processor to Main." : "Inspect levels, mono loss and kick overlap.", quiet, 13);
            text(c, box.removeFromTop(24), i ? "Use Assist or adjust each module by hand." : "The scan bypasses all Main processing.", quiet, 13);
            auto action = box.removeFromBottom(36);
            if (i) button(c, action, "Add Sonora Master", true, [this] {
                if (editable() && ctx().addMasterDevice) ctx().addMasterDevice(mainTrack(), -3, 0);
                layout();
            });
            else button(c, action, "Open Mix Check", false, [this] { showPage(Page::Mix); });
        }
        return;
    }
    button(c, header.removeFromRight(93), "Reset meters", false, [this] { reset(); }, "Restart Main measurements and history");
    header.removeFromRight(6);
    const bool hearingFile = x.referencePlayer && x.referencePlayer->selected;
    const std::string listenTo = hearingFile ? "Reference file" : audition_ == Compare::Direct ? "My song" :
        ! trims_.ready ? "Measuring levels…" : audition_ == Compare::Before ? "Before mastering" : "After mastering";
    button(c, header.removeFromRight(170), "Hear   " + listenTo + "  ▾", hearingFile || audition_ != Compare::Direct,
        [this] { monitorMenu(); }, "Choose what you hear. Listening never affects export.");
    if (header.w > 200) text(c, header.reduced(14, 0), masterStatus_, teal, 12, Align::Left, true);
    auto left = body.removeFromLeft(std::clamp(width() * .205f, 190.f, 310.f));
    auto right = body.removeFromRight(std::clamp(width() * .215f, 224.f, 320.f));
    paint::fillRounded(c, left, 7, panel);
    paint::fillRounded(c, right, 7, panel);
    auto setup = left.reduced(10);
    text(c, setup.removeFromTop(28), "Mastering assistant", ink, 15, Align::Left, true);
    setup.removeFromTop(9);
    assistant(c, setup);
    delivery(c, right.reduced(10));
    plot(c, body.reduced(10, 0));
}

void MasteringView::scanMix(bool links)
{
    auto& x = ctx();
    if (! editable() || ! x.scanMaster)
    {
        mixNotice_ = "Stop recording and check editing permissions before scanning.";
        return;
    }
    mixNotice_.clear();
    if (x.referencePlayer) x.referencePlayer->selected = false;
    audition(Compare::Direct);
    engine::MasterScanRequest request;
    request.mixCheck = true;
    x.scanMaster(request, [this, links, song = x.song, guard = std::weak_ptr<int>(lifetime_)](const auto& result) {
        if (! guard.expired() && ctx().song == song && visible && result.error.empty() && ! result.mix.tracks.empty())
        {
            showMixCheck(result);
            if (links)
            {
                showPage(Page::Links);
            }
        }
    });
}

void MasteringView::showMixCheck(const engine::MasterScanResult& result)
{
    if (result.mix.tracks.empty() || (int) result.mix.tracks.size() != mainTrack()) return;
    showPage(Page::Mix);
    if (rawLinks_) { rawLinks_ = false; suggestions_.clear(); }
    mix_ = result.mix;
    mixRange_ = result.output.loudnessRange;
    mixSong_ = ctx().song;
    mixStructure_ = ctx().trackStructure();
    skippedFx_ = (int) mixSong_->main.devices.size();
    mixScroll_ = mixSelected_ = mixPair_ = 0;
    mixNotice_.clear();
    warnings_ = true;
    reviewSection_ = -1;
    linkStatus_.clear();
    findings_.clear();
    gains_.clear();
    subReview_ = false;
    channelNames_.clear();
    for (int i = 0; i < mainTrack(); ++i)
    {
        const auto& m = mix_.tracks[(size_t) i];
        const auto prefix = i >= ctx().numTracks() ? "RET   " : ctx().trackAt(i)->kind == model::TrackKind::Group ? "BUS   " : "";
        channelNames_.push_back(std::to_string(i + 1) + "    " + prefix + ctx().trackDisplayName(i));
        if (m.trim < 0 || m.peak > -.5f)
            findings_.push_back({"High peak", number(m.peak) + " dBTP   ·   Whole song",
                m.trim < 0 ? "Lower this channel to leave peak headroom" : "Lower the channel level", i, -1, -1, m.trim});
        if (m.cancellation())
        {
            const bool low = m.bands[0] > .1f && m.lowMono < -4;
            const float loss = low ? m.lowMono : m.mono;
            findings_.push_back({"Mono loss", (loss < -99 ? "Null in mono" : signedDb(loss) + " in mono") +
                (low ? " below 120 Hz" : ""), "Check polarity and stereo width", i});
        }
    }
    for (size_t j = 0; j < mix_.pairs.size(); ++j)
    {
        const auto& pair = mix_.pairs[j];
        if (pair.gap >= 6) continue;
        const bool canDuck = ! pair.dips.empty() && available(ctx(), pair.bass);
        findings_.push_back({"Kick overlap", channelNames_[(size_t) pair.kick] + " minus bass   " + signedDb(pair.gap),
            canDuck ? "Duck bass at " + std::to_string(pair.dips.size()) + " attacks" : "Shorten the bass tail",
            pair.bass, (int) j, -1, canDuck ? -4.f : 0.f});
    }
    if (mix_.main.peak > -1)
        findings_.push_back({"Headroom", number(mix_.main.peak) + " dBTP before Main", "Lower the loudest buses"});
    if (mix_.main.cancellation())
        findings_.push_back({"Mono loss", "Cancellation in the summed mix", "Check the widest channels in mono"});
    if (mix_.heavy >= 0 && mix_.sections[(size_t) mix_.heavy].subVsMid > 10)
        findings_.push_back({"Sub balance", "30–55 Hz is " + number(mix_.sections[(size_t) mix_.heavy].subVsMid) +
            " dB above 500 Hz–2 kHz", "Check for buried mids before reducing bass here", -1, -1, mix_.heavy, 0, true});
    if (mix_.contrast() > 10)
        findings_.push_back({"Section gap", number(mix_.contrast()) + " LU between sections",
            "Keep the contrast or lift selected tracks here", -1, -1, mix_.quiet});
    repaint();
}

bool MasteringView::mixCurrent() const
{
    return ctx().song && mixSong_ == ctx().song && mixStructure_ == ctx().trackStructure()
        && mainTrack() == (int) mix_.tracks.size();
}

int MasteringView::findingSlot(const Finding& f) const
{
    if (f.trim >= 0 || ! mixCurrent()) return -1;
    const auto& chain = ctx().trackAt(f.track)->devices;
    const auto it = std::find_if(chain.begin(), chain.end(), [&](const auto& d) {
        return engine::mixUtility(d) && d.displayName == (f.pair >= 0 ? "Mix Check • Bass duck" : "Mix Check • Trim");
    });
    return it == chain.end() ? -1 : (int) (it - chain.begin());
}

int MasteringView::deviceCount(engine::MixCleanup kind) const
{
    int count = 0;
    for (int i = 0; i < mainTrack(); ++i)
        for (const auto& d : ctx().trackAt(i)->devices)
            if (kind == engine::MixCleanup::ToneGroups ? d.type == "SonoraToneGroup" : engine::mixUtility(d)) ++count;
    return count;
}

void MasteringView::confirmCleanup(engine::MixCleanup kind)
{
    auto& u = ctx();
    if (! editable() || ! u.applyEdit || ! u.askChoice) return;
    const bool tones = kind == engine::MixCleanup::ToneGroups;
    const int total = deviceCount(kind);
    const auto count = std::to_string(total);
    const auto message = tones ? "Remove " + count + " Sonora Tone Group inserts across both band modes and their automation? Mix Check edits stay." :
        "Remove " + count + " Utilities named by Mix Check and their automation? EQ Links and other Utilities stay.";
    u.askChoice(tones ? "Unlink all track EQs?" : "Clear Mix Check edits?",
        message + " Main, frozen and disabled tracks stay unchanged. Undo in one step.",
        {"Cancel", tones ? "Unlink all" : "Clear edits"}, 0, 0,
        [this, kind, tones, total, song = u.song, structure = u.trackStructure(), guard = std::weak_ptr<int>(lifetime_)](int choice) {
            if (choice != 1 || guard.expired() || ! editable() || ctx().song != song ||
                structure != ctx().trackStructure() || ! ctx().applyEdit || deviceCount(kind) != total) return;
            auto command = engine::removeMixDevices(*song, kind);
            if (command.apply) ctx().applyEdit(std::move(command));
            if (guard.expired() || ctx().song != song) return;
            const int left = deviceCount(kind);
            if (tones)
            {
                lastToneCount_ = left;
                if (mixCurrent()) suggestLinks(detailedBands_);
                mixNotice_ = "EQ Links changed. Scan again for updated measurements.";
                linkStatus_ = left ? std::to_string(left) + " remain. Check frozen or disabled tracks." : "Unlinked all   ·   ⌘Z to undo";
            }
            else
            {
                lastMixCount_ = left;
                mix_ = {};
                findings_.clear();
                suggestions_.clear();
                gains_.clear();
                reviewSection_ = -1;
                mixScroll_ = 0;
                mixNotice_ = left ? std::to_string(left) + " remain. Check frozen or disabled tracks." :
                    "Mix Check edits cleared. Scan again for fresh measurements. Undo with ⌘Z.";
            }
            repaint();
        });
}

float MasteringView::gainFor(GainKey key, float proposed) const
{
    const auto it = gains_.find(key);
    return it == gains_.end() ? proposed : it->second;
}

void MasteringView::gainEditor(SkCanvas& c, Rect box, GainKey key, float proposed)
{
    const float value = gainFor(key, proposed);
    const float low = proposed > 0 ? .1f : key.first < 0 ? -6.f : -3.f;
    const float high = proposed > 0 ? 3.f : -.1f;
    const auto change = [this, key, low, high](float v) {
        gains_[key] = std::clamp(std::round(10 * v) / 10, low, high);
        mixNotice_.clear();
        repaint();
    };
    button(c, box.removeFromLeft(24), "−", false, [change, value] { change(value - .1f); });
    button(c, box.removeFromRight(24), "+", false, [change, value] { change(value + .1f); });
    box = box.reduced(2, 0);
    paint::fillRounded(c, box, 3, base);
    text(c, box, signedDb(value), std::abs(proposed - value) > .05f ? gold : ink, 12, Align::Centre, true);
    hits_.push_back({box, "Click to type a gain. Suggested " + signedDb(proposed), [this, change, box, value, low, high](const MouseEvent&) {
        beginValueEntry(*this, box, number(value), [this, change, low, high](const std::string& input) {
            const auto v = readValue(input, ValueUnit::Decibels);
            if (! v || ! std::isfinite(v->value) || (v->unitWritten && v->unit != ValueUnit::Decibels) ||
                v->value < low - .0001 || v->value > high + .0001)
            {
                mixNotice_ = "Enter " + number(low) + " to " + number(high) + " dB. Value unchanged.";
                return;
            }
            change((float) v->value);
        });
    }});
}

std::vector<engine::MixAdjustment> MasteringView::pendingMix(int only) const
{
    std::vector<engine::MixAdjustment> batch;
    if (! mixCurrent()) return batch;
    if (reviewSection_ >= 0)
    {
        const auto& part = mix_.sections[(size_t) reviewSection_];
        for (const auto& lane : part.channels)
        {
            const float proposed = subReview_ ? lane.cut : lane.lift;
            if ((only >= 0 && only != lane.track) || std::abs(proposed) < .05f || ! available(ctx(), lane.track) ||
                passageSlot(lane.track, reviewSection_) >= 0) continue;
            const auto db = gainFor({reviewSection_ * 2 + (int) subReview_, lane.track}, proposed);
            batch.push_back({lane.track, mix_.tracks[(size_t) lane.track].id, db, nullptr, part.beat, part.end});
        }
        return batch;
    }
    for (int i = 0; i < (int) findings_.size(); ++i)
    {
        const auto& f = findings_[(size_t) i];
        if ((only >= 0 && i != only) || f.trim >= 0 || f.skipped || findingSlot(f) >= 0 || ! available(ctx(), f.track)) continue;
        // Multiple kick pairs can target the same bass. Offer the first unskipped pair in a batch.
        if (f.pair >= 0 && std::any_of(batch.begin(), batch.end(), [&](const auto& a) { return a.track == f.track && a.duck; })) continue;
        batch.push_back({f.track, mix_.tracks[(size_t) f.track].id, gainFor({-1, i}, f.trim),
                         f.pair < 0 ? nullptr : &mix_.pairs[(size_t) f.pair]});
    }
    return batch;
}

void MasteringView::applySuggestions(int only)
{
    if (! editable() || ! ctx().applyMixAdjustments) return;
    const auto batch = pendingMix(only);
    if (batch.empty()) return;
    const int before = deviceCount(engine::MixCleanup::Utilities);
    ctx().applyMixAdjustments(batch);
    lastMixCount_ = deviceCount(engine::MixCleanup::Utilities);
    const int added = lastMixCount_ - before;
    mixNotice_ = added > 0 ? "Applied " + std::to_string(added) + "   ·   ⌘Z to undo   ·   Scan again to measure" :
        "No change. Check track permissions or scan again.";
}

void MasteringView::selectSection(int index)
{
    if (! mixCurrent() || (size_t) index >= mix_.sections.size()) return;
    reviewSection_ = index;
    sectionScroll_ = 0;
    mixNotice_.clear();
    seek(mix_.sections[(size_t) index].beat);
}

int MasteringView::passageSlot(int track, int section) const
{
    const auto* lane = ctx().trackAt(track);
    if (! lane) return -1;
    const auto& devices = lane->devices;
    const auto bar = std::to_string(1 + 16 * section);
    const auto it = std::find_if(devices.begin(), devices.end(), [&](const auto& d) {
        return d.type == "StereoGain" && (d.displayName == "Mix Check • Lift at bar " + bar ||
                                            d.displayName == "Mix Check • Cut at bar " + bar);
    });
    return it == devices.end() ? -1 : (int) (it - devices.begin());
}

void MasteringView::showAppliedGain(SkCanvas& c, Rect action, int track, int slot)
{
    const auto g = mixGain(ctx(), track, slot);
    const auto status = g.status();
    const auto label = g.action();
    if (! label.empty())
        button(c, action.removeFromRight(93), label, false, [this, track, slot] {
            if (mixCurrent()) mixGain(ctx(), track, slot).audition(ctx(), track);
        }, g.overridden ? "Restore gain automation for this track" : "Play the song where this gain takes effect");
    const auto target = MixGain::db(g.target);
    const auto detail = status.empty() ? "✓  " + target + (g.trim ? "   ·   Whole song" : g.duck ? "   ·   Dip" : "   ·   Local") : status;
    text(c, action, detail, status.empty() ? teal : gold, 12, Align::Centre, true);
}

void MasteringView::sectionReview(SkCanvas& c, Rect area)
{
    const auto& part = mix_.sections[(size_t) reviewSection_];
    const auto total = (int) mix_.sections.size();
    const auto bar = [](int i) { return std::to_string(1 + 16 * i); };
    const bool tall = area.h > 420;
    paint::fillRounded(c, area, 8, panel);
    area = area.reduced(16, 10);
    auto head = area.removeFromTop(31);
    const double perBar = 4. * std::max(1, ctx().song->timeSigNumerator) / std::max(1, ctx().song->timeSigDenominator);
    const auto range = "Bars " + bar(reviewSection_) + "–" + std::to_string((int) std::ceil(part.end / perBar));
    button(c, head.removeFromLeft(36), "‹", false, [this] { selectSection(std::max(0, reviewSection_ - 1)); });
    text(c, head.removeFromLeft(148), range, ink, 16, Align::Centre, true);
    button(c, head.removeFromLeft(36), "›", false, [this, total] { selectSection(std::min(total - 1, reviewSection_ + 1)); });
    head.removeFromLeft(14);
    text(c, head, number(part.lufs) + " LUFS   ·   " + number(part.peak) + " dBTP", teal, 14, Align::Left, true);
    if (mix_.loud >= 0 && head.w > 490)
        button(c, head.removeFromRight(173), "Cue loudest   ·   Bar " + bar(mix_.loud), false,
            [this] { seek(mix_.sections[(size_t) mix_.loud].beat); }, "Compare the loudest passage without changing the selection");
    head.removeFromRight(5);
    button(c, head.removeFromRight(119), "Cue passage", false, [this] { seek(mix_.sections[(size_t) reviewSection_].beat); });
    area.removeFromTop(7);
    if (tall)
    {
        auto strip = area.removeFromTop(88);
        for (int i = 0; i < total; ++i)
        {
            auto box = cell(strip, i, total);
            const auto v = mix_.sections[(size_t) i].lufs;
            const auto tint = i == reviewSection_ ? gold : i == mix_.loud ? teal : colour[0];
            hits_.push_back({box, "Bar " + bar(i) + "   /   " + number(v) + " LUFS", [this, i](const MouseEvent&) { selectSection(i); }});
            if (box.w > 24) text(c, box.removeFromBottom(20), bar(i), tint, 11, Align::Centre);
            paint::fillRounded(c, box, 3, field);
            paint::fillRounded(c, box.removeFromBottom(box.h * std::clamp((v + 48) / 48, 0.f, 1.f)), 3, tint);
        }
        area.removeFromTop(7);
    }
    const float gap = mix_.loud >= 0 ? mix_.sections[(size_t) mix_.loud].lufs - part.lufs : 0;
    const auto pending = pendingMix().size();
    auto actions = area.removeFromTop(30);
    button(c, actions.removeFromLeft(90), "Levels", ! subReview_, [this] { subReview_ = false; sectionScroll_ = 0; });
    actions.removeFromLeft(4);
    button(c, actions.removeFromLeft(117), "Sub sources", subReview_, [this] { subReview_ = true; sectionScroll_ = 0; });
    if (pending)
        button(c, actions.removeFromRight(165), (subReview_ ? "Apply all cuts (" : "Apply all lifts (") + std::to_string(pending) + ")",
            true, [this] { applySuggestions(); }, "Use the displayed gains for every remaining suggestion in this passage. Undo together with ⌘Z.");
    actions = actions.reduced(12, 0);
    const bool measured = part.subVsMid > -200;
    const auto balance = measured ? "30–55 Hz vs mids   " + signedDb(part.subVsMid) : "Too little signal to compare bands";
    text(c, actions, subReview_ ? balance : gap >= 2.5f && part.lufs > -60 ?
         number(gap) + " LU below loudest   ·   Keep contrast or lift selected tracks" : "Local gain   ·   These bars only", ink, 12, Align::Left, true);
    if (tall)
    {
        area.removeFromTop(5);
        const bool adjusted = std::any_of(part.channels.begin(), part.channels.end(), [this](const auto& lane) {
            return passageSlot(lane.track, reviewSection_) >= 0;
        });
        text(c, area.removeFromTop(22), ! pending && adjusted ?
            "Play the adjusted bars to hear the gain. It returns to 0 dB outside this passage. Scan again to measure the result." : subReview_ ?
            (! measured || part.subVsMid <= 10 ? "Share is each track’s part of the 30–55 Hz energy. No strong sub imbalance detected in these bars." : pending ? "Share shows where the sub comes from. If mids sound buried, try a cut here. It lowers the whole track only within these bars." :
             "Share shows where the sub comes from. If mids sound buried, try a small 40 Hz EQ cut on the leading source. No new automatic cuts.") :
            (pending ? "Click dB to edit. Each Utility fades in and out within these bars. Compare with the drop before applying." :
             "No new lifts suggested. Compare the drop first. Check peak headroom before raising levels manually."), quiet, 12);
    }
    auto channels = part.channels;
    if (subReview_) std::stable_sort(channels.begin(), channels.end(), [](const auto& a, const auto& b) { return a.subShare > b.subShare; });
    const auto column = std::clamp(area.w * .14f, 96.f, 158.f);
    auto label = area.removeFromTop(33);
    text(c, label.removeFromRight(230), "LOCAL GAIN   /   CLICK dB TO EDIT", quiet, 11, Align::Centre, true);
    text(c, label.removeFromRight(column), "PEAK   dBFS", quiet, 11, Align::Centre, true);
    text(c, label.removeFromRight(column), subReview_ ? "SUB SHARE" : "RMS   dBFS", quiet, 11, Align::Centre, true);
    text(c, label, "ACTIVE TRACKS    /    " + std::to_string(channels.size()), quiet, 11, Align::Left, true);
    tracks_ = area;
    const float h = tall ? 43.f : 35.f;
    const int rows = std::max(1, (int) (area.h / h));
    sectionScroll_ = std::clamp(sectionScroll_, 0, std::max(0, (int) part.channels.size() - rows));
    if (part.channels.empty()) text(c, area, "No active source tracks detected in these bars.", quiet, 13, Align::Centre);
    for (int i = sectionScroll_; i < std::min(sectionScroll_ + rows, (int) part.channels.size()); ++i)
    {
        const auto& lane = channels[(size_t) i];
        auto row = area.removeFromTop(h);
        paint::line(c, row.x, row.y, row.right(), row.y, field);
        auto action = row.removeFromRight(230).reduced(4, (h - 27) / 2);
        const auto proposed = subReview_ ? lane.cut : lane.lift;
        if (const int slot = passageSlot(lane.track, reviewSection_); slot >= 0) showAppliedGain(c, action, lane.track, slot);
        else if (std::abs(proposed) > .05f && available(ctx(), lane.track))
        {
            button(c, action.removeFromRight(78), "Apply", true, [this, track = lane.track] { applySuggestions(track); },
                "Apply a gain envelope only in this passage. Undo with ⌘Z.");
            action.removeFromRight(7);
            gainEditor(c, action, {reviewSection_ * 2 + (int) subReview_, lane.track}, proposed);
        }
        else text(c, action, "Keep level", quiet, 12, Align::Centre);
        text(c, row.removeFromRight(column), number(lane.peak), quiet, 13, Align::Centre);
        text(c, row.removeFromRight(column), subReview_ ? number(100 * lane.subShare) + "%" : number(lane.rms), ink, 13, Align::Centre);
        if (row.w > 470)
        {
            auto meter = row.removeFromRight(188).reduced(10, (h - 6) / 2);
            paint::fillRounded(c, meter, 3, field);
            paint::fillRounded(c, meter.removeFromLeft(meter.w * (subReview_ ? lane.subShare : std::clamp((lane.rms + 70) / 70, 0.f, 1.f))), 3, subReview_ ? gold : colour[0]);
        }
        text(c, row, channelNames_[(size_t) lane.track], ink, 13, Align::Left, true);
    }
    if (rows < (int) part.channels.size())
    {
        const float step = tracks_.h / (float) part.channels.size();
        paint::fillRounded(c, {tracks_.right() + 5, tracks_.y + step * (float) sectionScroll_, 3, step * (float) rows}, 1, quiet);
    }
}

void MasteringView::mixCheck(SkCanvas& c, Rect area)
{
    auto& x = ctx();
    const int changes = deviceCount(engine::MixCleanup::Utilities);
    if (changes != lastMixCount_) mixNotice_.clear();
    lastMixCount_ = changes;
    const bool ready = ! mix_.tracks.empty();
    const bool current = mixCurrent();
    auto route = area.removeFromTop(39);
    paint::fillRounded(c, route, 6, 0xff142e32);
    route = route.reduced(13, 0);
    const int fx = ready ? skippedFx_ : x.song ? (int) x.song->main.devices.size() : 0;
    text(c, route, "RAW MIX     /     " + std::to_string(fx) + " Main inserts, volume and pan " +
         (ready ? "bypassed during scan" : "will be bypassed during scan"), teal, 13, Align::Left, true);
    if (route.w > 710)
        text(c, route, (route.w > 940 ? "Scans include track FX, " : "Includes ") +
            std::to_string(deviceCount(engine::MixCleanup::ToneGroups)) + " Tone Groups and " +
            std::to_string(deviceCount(engine::MixCleanup::Utilities)) + " Mix Check edits", quiet, 12, Align::Right);
    area.removeFromTop(10);
    if (! ready)
    {
        paint::fillRounded(c, area, 8, panel);
        area = area.reduced(18);
        text(c, area.removeFromTop(38), "Channels to scan", ink, 21, Align::Left, true);
        text(c, area.removeFromTop(28), mixNotice_.empty() ?
            "Scan the mix, review optional edits and EQ Links, then scan again before mastering. No reference needed." :
            mixNotice_, mixNotice_.empty() ? quiet : gold, 13);
        auto head = area.removeFromTop(40);
        text(c, head.removeFromLeft(head.w * .5f), "TRACK", quiet, 11, Align::Left, true);
        text(c, head.removeFromLeft(head.w * .5f), "TYPE", quiet, 11, Align::Left, true);
        text(c, head, "SOURCE", quiet, 11, Align::Left, true);
        tracks_ = area;
        const float h = area.h > 520 ? 42.f : 34.f;
        const int count = (int) (area.h / h);
        mixScroll_ = std::clamp(mixScroll_, 0, std::max(0, mainTrack() - count));
        for (int i = mixScroll_; i < std::min(mainTrack(), mixScroll_ + count); ++i)
        {
            auto r = area.removeFromTop(h);
            const auto& lane = *x.trackAt(i);
            paint::line(c, r.x, r.y, r.right(), r.y, field);
            auto name = r.removeFromLeft(r.w * .5f);
            text(c, name.removeFromLeft(42), std::to_string(i + 1), quiet);
            text(c, name, x.trackDisplayName(i), ink, 14, Align::Left, true);
            text(c, r.removeFromLeft(r.w * .5f), i >= x.numTracks() ? "Return" : lane.kind == model::TrackKind::Group ? "Group" :
                lane.kind == model::TrackKind::Midi ? "MIDI" : "Audio", colour[0], 13);
            text(c, r, lane.deactivated ? "Disabled" : lane.mixer.speakerOn ? "Post-fader" : "Muted", quiet, 13);
        }
        return;
    }
    const bool reviewing = current && (size_t) reviewSection_ < mix_.sections.size();
    auto nav = area.removeFromTop(33);
    button(c, nav.removeFromLeft(135), "Warnings   " + std::to_string(findings_.size()), ! reviewing && warnings_, [this] { reviewSection_ = -1; warnings_ = true; mixScroll_ = 0; });
    nav.removeFromLeft(5);
    button(c, nav.removeFromLeft(148), "All channels   " + std::to_string(mix_.tracks.size()), ! reviewing && ! warnings_, [this] { reviewSection_ = -1; warnings_ = false; mixScroll_ = 0; });
    if (current && ! mix_.sections.empty())
    {
        nav.removeFromLeft(5);
        button(c, nav.removeFromLeft(116), "Passages", reviewing, [this] {
            subReview_ = false;
            selectSection(reviewSection_ >= 0 ? reviewSection_ : std::max(0, mix_.quiet));
        });
    }
    nav.removeFromLeft(15);
    text(c, nav, ! current ? "Track list changed. Scan again before applying." : ! mixNotice_.empty() ? mixNotice_ :
        changes ? "Measurements from last scan   ·   Scan again after edits" :
        "No changes applied   ·   Suggestions are optional", current && mixNotice_.empty() ? quiet : gold, 12);
    area.removeFromTop(10);
    if (reviewing) { sectionReview(c, area); return; }
    const auto& m = mix_.main;
    const bool tall = area.h > 505;
    const auto bar = [](int i) { return std::to_string(1 + 16 * i); };
    auto summary = area.removeFromTop(tall ? 77.f : 55.f);
    const auto stat = [&](int i, const char* label, const std::string& value, SkColor tint) {
        auto r = cell(summary, i, 6);
        paint::fillRounded(c, r, 6, panel);
        r = r.reduced(11, tall ? 9.f : 4.f);
        text(c, r.removeFromTop(17), label, quiet, 11, Align::Left, true);
        text(c, r, value, tint, tall ? 22.f : 16.f, Align::Left, true);
    };
    const int heavy = mix_.heavy;
    const float sub = heavy < 0 ? -200 : mix_.sections[(size_t) heavy].subVsMid;
    stat(0, "Integrated", number(m.lufs) + " LUFS", ink);
    stat(1, "True peak", number(m.peak) + " dBTP", m.peak > -1 ? red : teal);
    stat(2, "Loudness range", number(mixRange_) + " LU", ink);
    stat(3, "Mono loss", m.mono < -99 ? "Null" : signedDb(m.mono), m.cancellation() ? red : teal);
    stat(4, "Sub / mids", heavy < 0 ? "—" : signedDb(sub), sub > 10 ? gold : ink);
    stat(5, "Section gap", mix_.quiet == mix_.loud ? "—" : number(mix_.contrast()) + " LU", mix_.contrast() > 10 ? gold : ink);
    area.removeFromTop(10);
    if (warnings_)
    {
        paint::fillRounded(c, area, 8, panel);
        area = area.reduced(15, 8);
        auto head = area.removeFromTop(35);
        const int pending = (int) pendingMix().size();
        if (pending)
        {
            button(c, head.removeFromRight(168).reduced(0, 3), "Apply all trims & dips (" + std::to_string(pending) + ")",
                true, [this] { applySuggestions(); }, "All unskipped trims and one duck per bass. Passage adjustments stay separate. Undo with ⌘Z.");
            head.removeFromRight(16);
        }
        text(c, head, "Review suggestions", ink, 16, Align::Left, true);
        if (head.w > 590) text(c, head, "Click dB to edit   ·   Apply adds a Utility   ·   ⌘Z undoes", quiet, 12, Align::Right);
        tracks_ = area;
        if (findings_.empty())
        {
            text(c, area.removeFromTop(52), "No warnings detected. Open All channels to inspect levels and mono compatibility.", teal, 14);
            return;
        }
        const float h = tall ? 68.f : 58.f;
        const int rows = std::max(1, (int) (area.h / h));
        mixScroll_ = std::clamp(mixScroll_, 0, std::max(0, (int) findings_.size() - rows));
        for (int i = mixScroll_; i < std::min((int) findings_.size(), mixScroll_ + rows); ++i)
        {
            const auto& f = findings_[(size_t) i];
            const int slot = findingSlot(f);
            const bool done = slot >= 0;
            auto r = area.removeFromTop(h);
            paint::line(c, r.x, r.y, r.right(), r.y, field);
            auto action = r.removeFromRight(289).reduced(3, (h - 30) * .5f);
            auto name = r.removeFromLeft(std::min(330.f, r.w * .34f));
            const auto tint = done ? teal : f.skipped ? quiet : f.title == "Mono loss" ? red : gold;
            paint::fillRounded(c, name.removeFromLeft(4).reduced(0, 13), 2, tint);
            name.removeFromLeft(14);
            name.removeFromRight(8);
            name = name.reduced(0, (h - 42) * .5f);
            text(c, name.removeFromTop(19), f.title, tint, 12, Align::Left, true);
            text(c, name, f.track >= 0 ? channelNames_[(size_t) f.track] :
                f.section >= 0 ? "Bar " + bar(f.section) : "Full mix", f.skipped ? quiet : ink, 14, Align::Left, true);
            r = r.reduced(0, (h - 42) * .5f);
            text(c, r.removeFromTop(21), f.evidence, f.skipped ? quiet : ink, 13);
            text(c, r, f.advice, quiet, 13);
            if (done) showAppliedGain(c, action, f.track, slot);
            else if (f.skipped) button(c, action, "Skipped   ·   Restore", false, [this, i] { findings_[(size_t) i].skipped = false; });
            else if (! current) text(c, action, "Rescan required", quiet, 12, Align::Centre);
            else
            {
                button(c, action.removeFromRight(60), "Skip", false, [this, i] { findings_[(size_t) i].skipped = true; });
                action.removeFromRight(6);
                if (f.trim < 0)
                {
                    button(c, action.removeFromRight(78), "Apply", true, [this, i] { applySuggestions(i); },
                        f.pair >= 0 ? "Add editable Utility dips at kick attacks." : "Trim this channel for the whole song.");
                    action.removeFromRight(7);
                    gainEditor(c, action, {-1, i}, f.trim);
                }
                else if (f.section >= 0 && x.transport)
                    button(c, action, f.sub ? "Review sub sources" : "Review passage", false, [this, i] {
                        subReview_ = findings_[(size_t) i].sub;
                        selectSection(findings_[(size_t) i].section);
                    });
                else button(c, action, "Inspect levels", false, [this, i] {
                    const auto& item = findings_[(size_t) i];
                    warnings_ = false;
                    mixScroll_ = mixSelected_ = std::max(0, item.track);
                    mixPair_ = std::max(0, item.pair);
                });
            }
        }
        if ((int) findings_.size() > rows)
        {
            const float step = tracks_.h / (float) findings_.size();
            paint::fillRounded(c, {tracks_.right() + 6, tracks_.y + step * (float) mixScroll_, 3, step * (float) rows}, 1, quiet);
        }
        return;
    }
    auto side = area.removeFromRight(std::clamp(area.w * .295f, 290.f, 416.f));
    area.removeFromRight(10);
    paint::fillRounded(c, side, 7, panel);
    side = side.reduced(14);
    const auto& selected = mix_.tracks[(size_t) mixSelected_];
    text(c, side.removeFromTop(28), channelNames_[(size_t) mixSelected_], teal, 15, Align::Left, true);
    if (selected.audible())
    {
        text(c, side.removeFromTop(22), number(selected.rms) + " dBFS RMS     /     " + number(selected.lufs) + " LUFS", ink, 12);
        text(c, side.removeFromTop(22), "Mono below 120 Hz     " + (selected.bands[0] < .01f ? std::string("—") :
             selected.lowMono < -99 ? "Null" : signedDb(selected.lowMono)), selected.cancellation() ? red : quiet, 12);
        side.removeFromTop(10);
        auto mode = side.removeFromTop(26);
        button(c, cell(mode, 0, 2), "3 bands", ! eight_, [this] { eight_ = false; });
        button(c, cell(mode, 1, 2), "8 bands", eight_, [this] { eight_ = true; });
        side.removeFromTop(9);
        const int bands = eight_ ? 8 : 3;
        std::array<float, 3> broad{};
        for (int j = 0; j < 8; ++j) broad[j < 2 ? 0 : j < 6 ? 1 : 2] += selected.eqPower[(size_t) j];
        for (int i = 0; i < bands; ++i)
        {
            const float v = eight_ ? selected.eqPower[(size_t) i] : broad[(size_t) i];
            auto row = side.removeFromTop(tall ? 26.f : 19.f);
            text(c, row.removeFromLeft(57), eight_ ? std::string(model::masterLabels[(size_t) i]) + " Hz" : names[i], quiet, 11);
            text(c, row.removeFromRight(50), number(100 * v) + "%", ink, 11, Align::Right);
            row = row.reduced(0, (row.h - 7) / 2);
            paint::fillRounded(c, row, 3, field);
            paint::fillRounded(c, row.removeFromLeft(row.w * v), 3, bandColor(i));
        }
        text(c, side.removeFromTop(28), "Share of channel energy   ·   20 Hz – 20 kHz", quiet, 11);
    }
    else text(c, side.removeFromTop(28), "No output. Check clips, routing and mute.", quiet, 12);
    if (side.h > 88 && ! mix_.pairs.empty())
    {
        auto title = side.removeFromTop(28);
        if (mix_.pairs.size() > 1)
            button(c, title.removeFromRight(84), std::to_string(mixPair_ + 1) + " / " + std::to_string(mix_.pairs.size()) + "   ›", false,
                [this] { mixPair_ = (mixPair_ + 1) % (int) mix_.pairs.size(); });
        text(c, title, "Kick & bass", ink, 14, Align::Left, true);
        const auto& pair = mix_.pairs[(size_t) mixPair_];
        text(c, side.removeFromTop(23), channelNames_[(size_t) pair.kick] + " / " + channelNames_[(size_t) pair.bass], quiet);
        text(c, side.removeFromTop(23), "First 15 ms    " + signedDb(pair.gap) + "   •   " + std::to_string(pair.hits) + " hits", pair.gap < 6 ? gold : teal);
    }
    auto timeline = area.removeFromBottom(tall ? 155.f : 104.f);
    paint::fillRounded(c, timeline, 7, panel);
    timeline = timeline.reduced(12, 7);
    auto caption = timeline.removeFromTop(21);
    text(c, caption, "Arrangement    /    LUFS per 16 bars", ink, 12, Align::Left, true);
    if (caption.w > 440) text(c, caption, "Click to review a passage", quiet, 11, Align::Right);
    const int count = (int) mix_.sections.size();
    for (int i = 0; i < count; ++i)
    {
        auto r = cell(timeline, i, count);
        const auto& w = mix_.sections[(size_t) i];
        const SkColor tint = i == mix_.loud ? teal : i == mix_.quiet ? gold : colour[0];
        hits_.push_back({r, "Bar " + bar(i) + "    " + number(w.lufs) + " LUFS    /    Sub vs mids   " + signedDb(w.subVsMid),
            [this, i](const MouseEvent&) { selectSection(i); }});
        text(c, r.removeFromBottom(16), bar(i), quiet, 10, Align::Centre);
        if (r.w > 32 && tall) text(c, r.removeFromTop(17), number(w.lufs), tint, 10, Align::Centre);
        r = r.reduced(0, 3);
        paint::fillRounded(c, r, 3, field);
        paint::fillRounded(c, r.removeFromBottom(r.h * std::clamp((w.lufs + 48) / 48, 0.f, 1.f)), 3, tint);
    }
    area.removeFromBottom(10);
    paint::fillRounded(c, area, 7, panel);
    area = area.reduced(12, 9);
    auto heading = area.removeFromTop(26);
    const int channelCount = (int) mix_.tracks.size();
    text(c, heading, "Channels   /   " + std::to_string(channelCount), ink, 15, Align::Left, true);
    const bool wide = area.w > 640;
    const float fieldWidth = std::min(91.f, area.w / (wide ? 9.f : 7.f));
    const auto row = [&](Rect r, const engine::MixChannel* a, int index) {
        const bool signal = a && a->audible();
        const auto col = [&](const char* name, std::string val, SkColor tint) {
            text(c, r.removeFromRight(fieldWidth), ! a ? name : signal ? val : "—", ! a || ! signal ? quiet : tint, a ? 12.f : 10.5f, Align::Centre, ! a);
        };
        col("MONO dB", a && a->mono < -99 ? "Null" : a ? number(a->mono) : "", a && a->mono < -4 ? red : ink);
        col("CORR", a ? number(a->correlation, 2) : "", a && a->correlation < 0 ? red : quiet);
        col("dBTP", a ? number(a->peak) : "", a && a->peak > -.5f ? gold : ink);
        col("LUFS I", a ? number(a->lufs) : "", ink);
        if (wide)
        {
            auto meter = r.removeFromRight(fieldWidth * 1.6f).reduced(8, 0);
            if (! a) text(c, meter, "ENERGY", quiet, 10.5f, Align::Centre, true);
            else if (signal)
            {
                meter = meter.reduced(0, (meter.h - 7) / 2);
                const float w = meter.w;
                for (int i = 0; i < 5; ++i) paint::fill(c, meter.removeFromLeft(w * a->bands[(size_t) i]), bandColor(i));
            }
        }
        if (! a) { text(c, r, "POST-FADER", quiet, 10.5f, Align::Left, true); return; }
        const bool group = channelNames_[(size_t) index].find("    BUS   ") != std::string::npos;
        paint::fillRounded(c, r.removeFromLeft(4).reduced(0, 6), 2, a->cancellation() ? red : a->trim < 0 ? gold : signal ? teal : field);
        r.removeFromLeft(9);
        text(c, r, channelNames_[(size_t) index], signal ? ink : quiet, 12, Align::Left, group);
    };
    row(area.removeFromTop(27), nullptr, -1);
    tracks_ = area;
    const float height = tall ? 33.f : 27.f;
    const int visibleRows = std::max(1, (int) (area.h / height));
    mixScroll_ = std::clamp(mixScroll_, 0, std::max(0, channelCount - visibleRows));
    for (int i = mixScroll_; i < std::min(channelCount, mixScroll_ + visibleRows); ++i)
    {
        const int index = i;
        auto r = area.removeFromTop(height);
        if (index == mixSelected_) paint::fillRounded(c, r, 4, 0xff25464e);
        else if (i % 2) paint::fillRounded(c, r, 4, 0xff1d2632);
        row(r, &mix_.tracks[(size_t) index], index);
        hits_.push_back({r, "Inspect " + channelNames_[(size_t) index] + " • Mono compares (L+R)/2 with average stereo power",
            [this, index](const MouseEvent&) { mixSelected_ = index; }});
    }
    if (channelCount > visibleRows)
    {
        const float h = tracks_.h / (float) channelCount;
        paint::fillRounded(c, {tracks_.right() + 4, tracks_.y + h * (float) mixScroll_, 3, h * (float) visibleRows}, 1, quiet);
    }
}

void MasteringView::openEq(const UiContext::WavetableKey& key)
{
    editor_ = key;
    band_ = 0;
    eqSpectrum_ = std::make_unique<dsp::DeviceSpectrum>();
    inputSpectrum_ = std::make_unique<dsp::DeviceSpectrum>();
}

Eq* MasteringView::eqTarget() const
{
    const auto& x = ctx();
    if (! x.song) return nullptr;
    if (! editor_) return find<Eq>(x, mainTrack());
    const auto site = ProFaceWindowView::find(x, *editor_);
    return site ? dynamic_cast<Eq*>(site->processor) : nullptr;
}

devices::DeviceProcessor* MasteringView::processor(int id) const
{
    return id == 0 ? eqTarget() : stage(ctx(), mainTrack(), id);
}

void MasteringView::menu(const std::vector<std::string>& labels, int selected, std::function<void(int)> pick)
{
    std::vector<bool> ticks(labels.size());
    if (selected >= 0 && (size_t) selected < ticks.size()) ticks[(size_t) selected] = true;
    auto safe = [this, count = labels.size(), song = ctx().song, fn = std::move(pick)](int i) {
        if (Widget::isAlive(this) && visible && ctx().song == song && (size_t) i < count) { fn(i); repaint(); }
    };
    if (ctx().showChoices) ctx().showChoices(labels, ticks, std::move(safe));
    else
    {
        juce::PopupMenu popup;
        for (size_t i = 0; i < labels.size(); ++i) popup.addItem((int) i + 1, juce::String::fromUTF8(labels[i].c_str()), true, ticks[i]);
        popup.showMenuAsync(juce::PopupMenu::Options(), [fn = std::move(safe)](int i) { if (i) fn(i - 1); });
    }
}

void MasteringView::bypass()
{
    auto& x = ctx();
    const int main = mainTrack();
    if (! editable() || (size_t) main >= x.graph->nodes.size()) return;
    auto& ids = x.masterBypassIds;
    const bool restore = ! ids.empty();
    const auto& processors = x.graph->nodes[(size_t) main].processorForModelDevice;
    const auto& chain = x.song->main.devices;
    for (size_t i = 0; i < processors.size() && i < chain.size(); ++i)
    {
        auto* d = processors[i];
        if (! d) continue;
        if (restore)
        {
            if (std::find(ids.begin(), ids.end(), chain[i].id) != ids.end()) d->setBypassed(false);
        }
        else if (! d->isBypassed())
        {
            ids.push_back(chain[i].id);
            d->setBypassed(true);
        }
    }
    if (restore) ids.clear();
    if (restore || ! ids.empty()) reset();
}

void MasteringView::audition(Compare::Mode mode)
{
    auto& x = ctx();
    if (mode != Compare::Direct && (x.recording || x.recordingRequested || x.exportOpen)) return;
    if (mode != Compare::Direct && x.referencePlayer) x.referencePlayer->selected = false;
    audition_ = mode;
    if (x.monitor) x.monitor->comparison.select(mode, trims_);
}

void MasteringView::clearScan()
{
    rawLinks_ = false;
    whole_ = matched_ = false;
    project_ = {};
    analyzed_ = false;
    targetLufs_ = -200;
    trims_ = {};
    audition(Compare::Direct);
}

float MasteringView::freeCeiling() const
{
    if (auto* master = find<Master>(ctx(), mainTrack())) return master->getParameter(master->find("MaxCeiling"));
    if (auto* limiter = find<Limit>(ctx(), mainTrack())) return limiter->getParameter(Limit::Ceiling);
    return 0;
}

void MasteringView::scan(bool match, bool preset)
{
    auto& x = ctx();
    if (! editable() || ! x.scanMaster) return;
    engine::MasterScanRequest request;
    request.assisted = match || preset;
    request.style = style_;
    request.freeMode = delivery_ == Delivery::Free;
    // A verified pass may require a lower limiter setting than its requested
    // true-peak limit. Reusing that setting as a new target would drift on every run.
    const auto ceiling = freeCeiling();
    request.ceiling = request.freeMode ? (matched_ && std::abs(ceiling - appliedCeiling_) < .001f
        ? requestedCeiling_ : ceiling) : delivery_ == Delivery::Spotify ? -2.1f : -1.1f;
    if (match)
    {
        const auto* ref = x.referencePlayer ? x.referencePlayer->file() : nullptr;
        if (! ref) { choose(); return; }
        if (load_) return;
        request.match = true;
        request.reference = ref->profile;
        request.referenceFocus = ref->focus;
        request.targetLufs = ref->lufs;
        if (delivery_ == Delivery::Spotify && ref->lufs <= -14) request.ceiling = -1.1f;
    }
    if (listening_) endListen(false);
    audition(Compare::Direct);
    if (x.referencePlayer) x.referencePlayer->selected = false;
    x.scanMaster(request, [this, song = x.song](const engine::MasterScanResult& result) {
        if (Widget::isAlive(this) && ctx().song == song && visible && result.error.empty() && result.output.integratedLufs > -70)
            receiveScan(result);
    });
}

void MasteringView::receiveScan(const engine::MasterScanResult& result)
{
    auto& x = ctx();
    masterStatus_ = "Measured only   ·   No preset applied";
    if (result.plan.match)
    {
        if (! editable() || ! x.applyMasterPlan) return;
        const auto before = x.masterVersion ? x.masterVersion() : 0;
        x.applyMasterPlan(result.plan);
        if (x.masterVersion && x.masterVersion() == before)
        {
            masterStatus_ = "No change applied to Main";
            return;
        }
        masterStatus_ = result.usedReference ? "Reference settings applied to Main" : "Genre settings applied to Main";
        eqSpectrum_.reset();
        band_ = 0;
    }
    reset();
    analysis_ = result.output;
    project_ = result.project;
    detailedBands_ = true;
    whole_ = analyzed_ = true;
    matched_ = result.plan.match;
    matchedFile_ = result.usedReference;
    targetLufs_ = result.targetLufs;
    peakReduction_ = result.peakReduction;
    requestedCeiling_ = result.requestedCeiling;
    appliedCeiling_ = result.plan.limiter[Limit::Ceiling];
    scanVersion_ = x.masterVersion ? x.masterVersion() : 0;
    structure_ = x.trackStructure();
    suggestions_ = result.suggestions;
    for (size_t i = 0; i < suggestions_.size(); ++i)
        if (! eligibleLink(x, (int) i)) suggestions_[i] = -1;
    trims_ = Compare::matching(analysis_.beforeLufs, analysis_.integratedLufs, analysis_.beforePeakDb, analysis_.truePeakDb);
    notice_.clear();
    repaint();
}

void MasteringView::listen()
{
    auto& x = ctx();
    if (listening_) { endListen(false); return; }
    if (! editable() || ! x.monitor || ! x.controls) return;
    resetSerial_ = x.monitor->snapshot().serial;
    reset();
    if (++pass_ == 0) ++pass_;
    listeningBank_ = x.controls;
    structure_ = x.trackStructure();
    progress_ = 0;
    correlationSum_ = 0;
    counted_ = 0;
    listening_ = true;
    if (x.referencePlayer) x.referencePlayer->selected = false;
    for (int i = 0; i < x.numTracks() && (size_t) i < x.controls->size(); ++i)
        if (available(x, i) && x.trackAt(i)->kind != model::TrackKind::Group && ! find<Tone>(x, i))
            (*x.controls)[(size_t) i].bandMeter.listen(pass_);
}

void MasteringView::endListen(bool keep)
{
    suggestions_.clear();
    if (auto bank = listeningBank_.lock())
    {
        for (size_t i = 0; i < bank->size(); ++i) (*bank)[i].bandMeter.listen(0);
        if (keep && ctx().controls == bank && structure_ == ctx().trackStructure())
        {
            analyzed_ = true;
            detailedBands_ = false;
            analysis_ = snapshot_;
            if (counted_) analysis_.correlation = (float) (correlationSum_ / (double) counted_);
            for (int i = 0; i < ctx().numTracks() && (size_t) i < bank->size(); ++i)
            {
                suggestions_.push_back(eligibleLink(ctx(), i) ? (*bank)[(size_t) i].bandMeter.suggestion(pass_) : -1);
            }
        }
    }
    listeningBank_.reset();
    listening_ = false;
}

void MasteringView::referenceCard(SkCanvas& c, Rect r)
{
    auto* player = ctx().referencePlayer;
    const auto* file = player ? player->file() : nullptr;
    const bool tall = r.h > 110;
    paint::fillRounded(c, r, 5, paint::mix(field, panel, .60f));
    r = r.reduced(7);
    auto title = r.removeFromTop(21);
    if (file)
    {
        button(c, title.removeFromRight(21), "×", false, [this] {
            ctx().referencePlayer->install({});
            useFile_ = false;
            if (matchedFile_) matched_ = false;
            notice_.clear();
        }, "Remove the local reference");
        title.removeFromRight(4);
    }
    button(c, title.removeFromRight(file ? 54 : 66), load_ ? "Reading" : file ? "Replace" : "Load file", false,
           [this] { choose(); }, "Load a local audio file for comparison and mastering");
    text(c, title, "Reference", ink, 12, Align::Left, true);
    if (! file)
    {
        text(c, r.removeFromTop(tall ? 32 : 24), notice_.empty() ? "No reference loaded" : notice_, quiet, 11);
        if (tall) text(c, r.removeFromTop(18), "Use a similar mix or a release you like.", quiet, 11);
        return;
    }
    auto info = r.removeFromTop(tall ? 21 : 20);
    auto stats = tall ? r.removeFromTop(16) : info.removeFromRight(69);
    text(c, stats, number(file->lufs) + " LUFS", gold, 11, tall ? Align::Left : Align::Right, true);
    if (tall)
        text(c, stats, number(file->peak) + " dBTP", file->peak > 0 ? red : quiet, 11, Align::Right);
    text(c, info, notice_.empty() ? file->name : notice_, ink, 11, Align::Left, true);
    auto bottom = r.removeFromBottom(21);
    button(c, bottom.removeFromLeft(tall ? 110 : 84), tall ? "Level match ref" : "Level ref", match_,
           [this] { match_ = ! match_; }, "Match reference listening level to Main. Mastering uses the original file loudness");
    text(c, bottom, match_ ? signedDb(trim_) : "Original", quiet, 11, Align::Right);
    auto wave = r.reduced(0, 4);
    if (wave.h < 8) return;
    paint::fillRounded(c, wave, 3, screen);
    const float progress = player->progress.load();
    const float xStep = wave.w / (float) file->waveform.size();
    for (size_t i = 0; i < file->waveform.size(); ++i)
    {
        const float x = wave.x + xStep * (float) i;
        const float h = std::clamp(file->waveform[i], .025f, 1.f) * wave.h * .44f;
        paint::line(c, x, wave.centreY() - h, x, wave.centreY() + h,
                    x < wave.x + wave.w * progress ? amber : 0xff8296a7, std::max(1.f, xStep));
    }
    const float cursor = wave.x + progress * wave.w;
    paint::line(c, cursor, wave.y, cursor, wave.bottom(), white, 1.4f);
    hits_.push_back({wave, "Click to seek the reference", [this, wave](const MouseEvent& e) {
        if (ctx().referencePlayer) ctx().referencePlayer->seek = std::clamp((e.x - wave.x) / wave.w, 0.f, 1.f);
    }});
}

void MasteringView::assistant(SkCanvas& c, Rect& area)
{
    auto& x = ctx();
    const bool tall = area.h >= 520;
    const auto* ref = x.referencePlayer ? x.referencePlayer->file() : nullptr;
    const bool fromFile = useFile_ && ref;
    const auto& style = engine::masterStyles[style_];
    auto foot = area.removeFromBottom(25);
    const bool restore = ! x.masterBypassIds.empty();
    if (restore || (x.song && ! x.song->main.devices.empty()))
        button(c, foot, restore ? "Restore Main FX" : "Bypass all Main FX", restore, [this] { bypass(); },
               "Switch off the active Main inserts. Restore leaves previously bypassed inserts off");
    else text(c, foot, "No Main inserts", quiet, 11, Align::Centre);

    if (tall) text(c, area.removeFromTop(23), "Mastering target", ink, 14, Align::Left, true);
    auto source = area.removeFromTop(26);
    button(c, cell(source, 0, 2), "Genre", ! fromFile, [this] { useFile_ = false; }, "Use the selected genre for tone and dynamics");
    button(c, cell(source, 1, 2), "Reference", fromFile, [this] {
        if (ctx().referencePlayer && ctx().referencePlayer->file()) useFile_ = true;
        else choose();
    }, "Use the file for tone and LUFS. The style shapes compression and peak control");
    area.removeFromTop(5);
    const std::string label = style_ == 0 && area.w > 205 ? "Melodic Progressive Psytrance" : style.name;
    button(c, area.removeFromTop(25), label + "    ▾", false, [this] {
        menu({"Melodic Progressive Psytrance", "Psytrance", "Techno", "House", "Minimal"}, style_, [this](int i) { style_ = i; });
    }, "Choose the dynamics style for your master");
    if (tall) text(c, area.removeFromTop(24), fromFile ? "File tone and LUFS   ·   Genre dynamics" : "Genre tone and dynamics", quiet, 11);
    area.removeFromTop(tall ? 10 : 6);
    referenceCard(c, area.removeFromTop(tall ? (ref ? 142 : 105) : (ref ? 101 : 65)));
    area.removeFromTop(tall ? 16 : 7);
    if (tall) text(c, area.removeFromTop(23), "Analyze only", ink, 14, Align::Left, true);
    auto actions = area.removeFromTop(25);
    button(c, cell(actions, 0, 2), listening_ ? "Cancel" : "Analyze 6 s", listening_, [this] { listen(); },
           "Listen to six audible seconds and suggest tone groups. Start playback to measure");
    if (! listening_)
        button(c, cell(actions, 1, 2), "Full track", false, [this] { scan(false); },
               "Measure the whole Arrangement and suggest track groups without changing any inserts");
    else
    {
        auto progress = cell(actions, 1, 2);
        paint::fillRounded(c, progress, 3, field);
        paint::fillRounded(c, progress.withWidth(progress.w * progress_), 3, paint::mix(field, accent, .75f));
        text(c, progress, progress_ > 0 ? number(progress_ * 100, 0) + "%" : "Press Play", ink, 11, Align::Centre, true);
    }
    area.removeFromTop(tall ? 12 : 7);
    if (listening_) { text(c, area.removeFromTop(26), "Listening to Main…", quiet, 11, Align::Centre); return; }
    button(c, area.removeFromTop(tall ? 36 : 29), fromFile ? "Apply reference to Main" : "Apply genre to Main", true,
           [this, fromFile] { scan(fromFile, ! fromFile); },
           "Analyze the full track and set the Master EQ and Sonora Master in one undo step. No WAV is created");
    area.removeFromTop(5);
    const auto& a = analysis_;
    if (analyzed_ && ! whole_)
    {
        auto plan = engine::masterPlan(style, delivery_ == Delivery::Free ? freeCeiling() : delivery_ == Delivery::Spotify ? -2 : -1,
            a.integratedLufs, a.truePeakDb, a.correlation, &a.profile, fromFile ? &ref->profile : nullptr,
            delivery_ == Delivery::Free, fromFile ? ref->lufs : -200.f);
        button(c, area.removeFromTop(23), "Apply 6 s suggestion", false, [this, plan] {
            if (! editable() || ! ctx().applyMasterPlan) return;
            const auto before = ctx().masterVersion ? ctx().masterVersion() : 0;
            ctx().applyMasterPlan(plan);
            masterStatus_ = ctx().masterVersion && ctx().masterVersion() == before ? "No change applied to Main" : "6 s settings applied to Main";
            reset();
        }, "Quick starting point only. Use the full master button to match loudness");
    }
    if (area.h < 35) return;
    if (matched_)
    {
        const float difference = a.integratedLufs - targetLufs_;
        const bool partial = std::abs(difference) > .5f || a.truePeakDb > requestedCeiling_;
        const auto status = a.truePeakDb > requestedCeiling_ ? "Check output peak" :
            project_.protectedDynamics ? "Below target · Dynamics protected" : partial ? "Check target" : "Master applied";
        text(c, area.removeFromTop(21), status, partial ? gold : teal, area.w < 214 ? 10 : 12, Align::Left, true);
        auto row = area.removeFromTop(19);
        text(c, row, "Master   " + number(a.integratedLufs) + " LUFS", teal, 11, Align::Left, true);
        text(c, row, std::string(matchedFile_ ? "Ref   " : "Goal   ") + number(targetLufs_), ink, 11, Align::Right);
        if (area.h > 47 && project_.breaks >= 2)
        {
            row = area.removeFromTop(19);
            text(c, row, "Drop / break", quiet, 11);
            text(c, row, number(project_.beforeContrast) + " → " + number(project_.afterContrast) + " LU", ink, 11, Align::Right);
        }
        if (area.h > 47 && project_.bassSource >= 0)
        {
            row = area.removeFromTop(19);
            text(c, row, "Bass vs mids", quiet, 11);
            text(c, row, signedDb(project_.lowChange), ink, 11, Align::Right);
        }
    }
    else if (analyzed_)
    {
        text(c, area.removeFromTop(21), whole_ ? "Full track measured" : "6 seconds measured", teal, 12, Align::Left, true);
        text(c, area.removeFromTop(20), number(a.integratedLufs) + " LUFS    " + number(a.truePeakDb) + " dBTP", ink, 11);
    }
    else
    {
        text(c, area.removeFromTop(20), "Full track   ·   No WAV export", quiet, 11, Align::Centre);
        if (tall) text(c, area.removeFromTop(20), juce::String::fromUTF8("Master EQ  →  Sonora Master").toStdString(), quiet, 11, Align::Centre);
    }
    if (analyzed_ && area.h >= 26)
    {
        const auto count = std::count_if(suggestions_.begin(), suggestions_.end(), [](int i) { return i >= 0; });
        if (count || whole_)
        {
            area.removeFromTop(4);
            button(c, area.removeFromTop(22), "Review EQ links", false,
                   [this] { detailedBands_ = whole_; showPage(Page::Links); },
                   "Review measured track energy. Linking tracks is a separate edit");
        }
    }
    // Keep the rest of the live Main chain visible. In particular a third-party
    // mastering processor would otherwise run upstream of the assistant unseen.
    const int main = mainTrack();
    if (area.h < 57 || ! x.song || ! x.graph || (size_t) main >= x.graph->nodes.size()) return;
    const auto& devices = x.song->main.devices;
    const auto& processors = x.graph->nodes[(size_t) main].processorForModelDevice;
    const std::array managed{stage(x, main, 0), stage(x, main, 1), stage(x, main, 2), stage(x, main, 3), stage(x, main, 4)};
    std::vector<size_t> other;
    for (size_t i = 0; i < processors.size() && i < devices.size(); ++i)
        if (processors[i] && std::find(managed.begin(), managed.end(), processors[i]) == managed.end())
            other.push_back(i);
    if (other.empty()) return;
    const int count = std::min((int) other.size(), (int) ((area.h - 32) / 25));
    auto list = area.removeFromBottom(32.f + 25 * (float) count);
    auto title = list.removeFromTop(23);
    text(c, title, "Other Main FX", ink, 12, Align::Left, true);
    if (count < (int) other.size())
        text(c, title, std::to_string(count) + " of " + std::to_string(other.size()), quiet, 11, Align::Right);
    for (int row = 0; row < count; ++row)
    {
        const auto i = other[(size_t) row];
        const auto& d = devices[i];
        const bool on = ! processors[i]->isBypassed();
        const auto& name = d.displayName.empty() ? d.type : d.displayName;
        auto line = list.removeFromTop(25).reduced(0, 2);
        button(c, line.removeFromRight(40), on ? "On" : "Off", on, [this, main, i, id = d.id] {
            auto& ui = ctx();
            if (! editable() || main != mainTrack() || (size_t) main >= ui.graph->nodes.size()
                || i >= ui.song->main.devices.size() || ui.song->main.devices[i].id != id) return;
            const auto& live = ui.graph->nodes[(size_t) main].processorForModelDevice;
            if (i >= live.size() || ! live[i]) return;
            live[i]->setBypassed(! live[i]->isBypassed());
            reset();
        }, (on ? "Bypass " : "Enable ") + name + " on Main, including exports");
        line.removeFromRight(5);
        text(c, line, name, on ? ink : quiet, 11);
    }
}

void MasteringView::suggestLinks(bool eight)
{
    if (! mixCurrent()) return;
    rawLinks_ = true;
    tracksPage_ = true;
    detailedBands_ = eight;
    structure_ = mixStructure_;
    suggestions_.assign((size_t) ctx().numTracks(), -1);
    for (int i = 0; i < ctx().numTracks(); ++i)
    {
        const auto& lane = mix_.tracks[(size_t) i];
        if (! eligibleLink(ctx(), i) || ! lane.audible()) continue;
        std::array<float, 8> energy{};
        for (int b = 0; b < 8; ++b)
            energy[(size_t) (eight ? b : b < 2 ? 0 : b < 6 ? 1 : 2)] += lane.eqPower[(size_t) b];
        const auto best = std::max_element(energy.begin(), energy.end());
        if (*best >= (eight ? .25f : .5f))
            suggestions_[(size_t) i] = (eight ? model::broadBands : 0) + (int) (best - energy.begin());
    }
}

void MasteringView::groups(SkCanvas& c, Rect area)
{
    auto& ui = ctx();
    const bool raw = mixCurrent();
    const bool measured = raw || analyzed_;
    const int devices = deviceCount(engine::MixCleanup::ToneGroups);
    if (lastToneCount_ != devices)
    {
        linkStatus_.clear();
        if (raw) suggestLinks(detailedBands_);
        lastToneCount_ = devices;
    }
    const int suggestions = (int) std::count_if(suggestions_.begin(), suggestions_.end(), [](int b) { return b >= 0; });
    const bool offered = suggestions > 0 && (rawLinks_ || detailedBands_ == whole_);
    int linkedByMode[2]{}, nonzero[2]{};
    for (int i = 0; i < mainTrack(); ++i)
        if (const auto* tone = find<Tone>(ui, i))
            for (int b = 0; b < model::toneBands; ++b)
                if (tone->getParameter(2 * b) >= .5f)
                {
                    const int mode = b < model::broadBands ? 0 : 1;
                    ++linkedByMode[mode];
                    if (std::abs(tone->getParameter(2 * b + 1)) >= .05f) ++nonzero[mode];
                }
    paint::fillRounded(c, area, 7, panel);
    area = area.reduced(16, 12);
    auto action = area.removeFromTop(31);
    if (devices)
    {
        button(c, action.removeFromRight(128), "Unlink all (" + std::to_string(devices) + ")", false,
            [this] { confirmCleanup(engine::MixCleanup::ToneGroups); },
            "Remove Tone Group inserts and automation across both modes. Mix Check and Main stay unchanged.");
        action.removeFromRight(6);
    }
    if (! raw)
    {
        button(c, action.removeFromRight(130), "Scan raw mix", true, [this] { scanMix(true); },
            "Measure the entire Arrangement without Main or a reference. Review links here before applying.");
        action.removeFromRight(6);
    }
    if (offered)
        button(c, action.removeFromRight(162), "Apply " + std::to_string(suggestions) + (suggestions == 1 ? " link" : " links"), true, [this] {
            if (! editable() || ! ctx().distributeTones || structure_ != ctx().trackStructure()) return;
            model::ToneGains gains{};
            for (int b = 0; b < model::toneBands; ++b) gains[(size_t) b] = groupGain(ctx(), mainTrack(), b);
            auto links = suggestions_;
            for (size_t i = 0; i < links.size(); ++i)
                if (links[i] >= 0 && ! eligibleLink(ctx(), (int) i)) links[i] = -1;
            const bool neutral = std::all_of(links.begin(), links.end(), [&](int b) {
                return b < 0 || std::abs(gains[(size_t) b]) < 1.e-6f;
            });
            ctx().distributeTones(links, gains);
            int added = 0;
            for (size_t i = 0; i < links.size(); ++i)
                if (links[i] >= 0)
                    if (const auto* d = find<Tone>(ctx(), (int) i); d && d->getParameter(2 * links[i]) >= .5f)
                    {
                        ++added;
                        suggestions_[i] = -1;
                    }
            lastToneCount_ = deviceCount(engine::MixCleanup::ToneGroups);
            linkStatus_ = added ? "Applied " + std::to_string(added) + (added == 1 ? " link" : " links") : "No links added";
            if (neutral && whole_ && ctx().masterVersion) scanVersion_ = ctx().masterVersion();
            else if (! neutral) invalidateScan();
        }, "Connect highlighted tracks to the gain controls at their current values. Undo with Cmd-Z.");
    text(c, action.removeFromLeft(118), "EQ Links", ink, 20, Align::Left, true);
    auto modes = action.removeFromLeft(220);
    for (int i = 0; i < 2; ++i)
        button(c, cell(modes, i, 2), (i ? "8 bands   ·   " : "3 bands   ·   ") + std::to_string(linkedByMode[i]), detailedBands_ == (i == 1), [this, i] {
            detailedBands_ = i == 1;
            linkStatus_.clear();
            if (mixCurrent()) suggestLinks(detailedBands_);
        });
    action.removeFromLeft(18);
    text(c, action, raw ? "Source    /    Last Mix Check" : analyzed_ ? whole_ ? "Source    /    Full track" :
        "Source    /    6 s analysis" : "Manual links", quiet, 12);
    area.removeFromTop(5);
    const int mode = detailedBands_ ? 1 : 0;
    std::string status = std::to_string(linkedByMode[mode]) + " linked";
    if (linkedByMode[mode] && ! nonzero[mode]) status += " at 0 dB";
    if (offered) status += "   ·   " + std::to_string(suggestions) + " pending";
    if (! measured) status += "   ·   No scan yet";
    if (! linkedByMode[mode] && linkedByMode[1 - mode])
        status += "   ·   " + std::to_string(linkedByMode[1 - mode]) + (mode ? " linked in 3 bands" : " linked in 8 bands");
    if (! linkStatus_.empty()) status += "   ·   " + linkStatus_;
    const auto hint = nonzero[mode] ? "New links inherit the gains below." : "Drag a linked gain to hear a change.";
    text(c, area.removeFromTop(27), status + "     /     " + hint + " Linked tracks only. Main EQ is separate.",
        offered ? gold : teal, 12, Align::Left, true);
    const int first = detailedBands_ ? model::broadBands : 0;
    const int bands = detailedBands_ ? (int) model::masterCentres.size() : model::broadBands;
    const auto tint = [&](int j) {
        return colour[detailedBands_ ? (j < 2 ? 0 : j < 6 ? 1 : 2) : j];
    };
    const auto label = [&](int j) -> std::string {
        return detailedBands_ ? std::to_string((int) model::masterCentres[(size_t) j]) + " Hz" : names[j];
    };
    area.removeFromTop(8);
    auto title = area.removeFromTop(73);
    const float labelWidth = area.w - std::clamp(.29f * area.w, 200.f, 330.f);
    auto controls = title.removeFromRight(labelWidth);
    text(c, title.removeFromTop(25), "LINKED GAIN    /    dB", quiet, 11, Align::Left, true);
    text(c, title.removeFromTop(20), "Drag a gain vertically", ink, 12);
    text(c, title, "Click a cell to link or unlink", quiet, 12);
    area.removeFromTop(10);
    auto key = area.removeFromTop(28);
    text(c, key.removeFromLeft(area.w - labelWidth), "CHANNEL", quiet, 11, Align::Left, true);
    text(c, key.removeFromLeft(152), "●   Suggested", gold, 12, Align::Left, true);
    text(c, key.removeFromLeft(150), "✓   Linked", teal, 12, Align::Left, true);
    text(c, key, "Energy per band", quiet, 11, Align::Right);
    auto footer = area.removeFromBottom(21);
    tracks_ = area;
    const int rows = std::max(0, (int) (area.h / 32));
    scroll_ = std::clamp(scroll_, 0, std::max(0, mainTrack() - rows));
    for (int i = scroll_; i < std::min(scroll_ + rows, mainTrack()); ++i)
    {
        auto row = area.removeFromTop(32).reduced(0, 2);
        const auto* track = ui.trackAt(i);
        if (! track) continue;
        const bool group = track->kind == model::TrackKind::Group;
        const auto buttons = row.removeFromRight(labelWidth);
        if (track->groupId >= 0) row.removeFromLeft(9);
        text(c, row.reduced(3, 0), std::to_string(i + 1) + "    " + ui.trackDisplayName(i), group ? gold : ink, 12, Align::Left, group);
        auto* t = find<Tone>(ui, i);
        for (int j = 0; j < bands; ++j)
        {
            const int b = first + j;
            const auto box = cell(buttons, j, bands);
            const bool on = t && t->getParameter(b * 2) >= .5f;
            const bool proposed = (size_t) i < suggestions_.size() && suggestions_[(size_t) i] == b;
            const auto background = on ? teal : proposed ? gold : field;
            paint::fillRounded(c, box, detailedBands_ ? 2 : 3, background);
            std::string tip = ui.trackDisplayName(i) + "  /  " + label(j);
            float energy = 0;
            if ((raw && (size_t) i < mix_.tracks.size()) || (detailedBands_ && (size_t) i < project_.bands.size()))
            {
                if (! raw) energy = project_.bands[(size_t) i][(size_t) j];
                else for (int k = 0; k < 8; ++k)
                    if ((detailedBands_ ? k : k < 2 ? 0 : k < 6 ? 1 : 2) == j)
                        energy += mix_.tracks[(size_t) i].eqPower[(size_t) k];
                if (! on && ! proposed && energy > .005f)
                {
                    auto bar = box;
                    paint::fillRounded(c, bar.removeFromLeft(box.w * energy), 2, paint::mix(field, tint(j), .32f));
                }
                tip += "  /  " + number(100 * energy, 0) + "% of track energy";
                if (! raw && (size_t) i < project_.activity.size())
                    tip += "  /  Active " + number(project_.activity[(size_t) i] * 100, 0) + "%";
            }
            const auto caption = std::string(on ? "✓  " : proposed ? "●  " : "") +
                (energy > .005f ? number(energy * 100, 0) + "%" : on ? "Linked" : proposed ? "Link" : "");
            text(c, box, available(ui, i) ? caption : "–", on || proposed ? paint::contrastText(background) : quiet,
                 box.w < 60 ? 10 : 12, Align::Centre, on || proposed);
            tip += on ? "  /  Linked" : proposed ? "  /  Suggested" : "";
            hits_.push_back({box, tip, [this, i, b](const MouseEvent&) {
                auto& u = ctx();
                if (! editable() || ! available(u, i)) return;
                const auto* prior = find<Tone>(u, i);
                const bool wasLinked = prior && prior->getParameter(2 * b) >= .5f;
                const float initial = groupGain(u, mainTrack(), b);
                if (auto* d = find<Tone>(u, i))
                {
                    const bool link = d->getParameter(2 * b) < .5f;
                    if (link) d->setParameter(2 * b + 1, initial);
                    d->setParameter(2 * b, link ? 1.f : 0.f);
                    if (std::abs(d->getParameter(2 * b + 1)) > 1.e-6f) invalidateScan();
                }
                else if (u.addMasterDevice)
                {
                    u.addMasterDevice(i, b, initial);
                    if (std::abs(initial) > 1.e-6f) invalidateScan();
                    else if (whole_ && u.masterVersion) scanVersion_ = u.masterVersion();
                }
                const auto* current = find<Tone>(u, i);
                const bool linked = current && current->getParameter(2 * b) >= .5f;
                if (linked != wasLinked && (size_t) i < suggestions_.size()) suggestions_[(size_t) i] = -1;
                lastToneCount_ = deviceCount(engine::MixCleanup::ToneGroups);
                linkStatus_ = linked == wasLinked ? "No link changed" : linked ? "Track linked" : "Track unlinked";
            }});
        }
    }
    if (mainTrack() > rows)
        text(c, footer, std::to_string(scroll_ + 1) + "–" + std::to_string(scroll_ + rows)
             + " of " + std::to_string(mainTrack()) + " channels   /   Scroll for more", quiet, 11);
    for (int j = 0; j < bands; ++j)
    {
        const int b = first + j;
        auto row = cell(controls, j, bands);
        int count = 0;
        for (int i = 0; i < mainTrack(); ++i)
            if (auto* t = find<Tone>(ui, i); t && t->getParameter(2 * b) >= .5f) ++count;
        const float gain = groupGain(ui, mainTrack(), b);
        paint::fillRounded(c, row, 4, field);
        const float end = row.centreX() + gain * row.w / 18;
        paint::line(c, row.centreX(), row.bottom() - 1, end, row.bottom() - 1, tint(j), 2);
        auto content = row.reduced(3);
        text(c, content.removeFromTop(20), label(j), tint(j), 12, Align::Centre, true);
        text(c, content.removeFromTop(26), count ? signedDb(gain) : "—", count ? ink : quiet, row.w < 90 ? 12 : 15, Align::Centre, true);
        text(c, content, count ? std::to_string(count) + " linked" : "Unlinked", quiet, 11, Align::Centre);
        const auto tip = label(j) + "  /  " + std::to_string(count) + " linked. Drag vertically. Linking a group and its children applies EQ twice";
        hits_.push_back({row, tip, [this, gain, b](const MouseEvent& e) {
            if (b >= model::broadBands) band_ = b - model::broadBands;
            drag_ = [this, gain, b, y = e.y](const MouseEvent& m) {
                if (! editable()) return;
                for (int i = 0; i < mainTrack(); ++i)
                    if (auto* t = find<Tone>(ctx(), i); t && available(ctx(), i) && t->getParameter(2 * b) >= .5f)
                    {
                        t->setParameter(2 * b + 1, gain + (y - m.y) * .08f);
                        linkStatus_ = "Linked gain changed";
                        invalidateScan();
                    }
            };
        }});
    }
}

void MasteringView::param(SkCanvas& c, Rect area, int id, int index)
{
    auto* d = processor(id);
    if (! d) return;
    const auto& p = d->parameters()[(size_t) index];
    const float v = d->getParameter(index);
    const bool choice = ! p.choices.empty();
    auto label = choice ? p.choices[(size_t) std::lround(v)] : p.isToggle ? (v > .5f ? "On" : "Off")
        : p.unit == "%" ? number(v * 100, 0) // the app's "%" parameters are 0..1 fractions
        : number(v, p.unit == "Hz" || (p.unit == "ms" && v >= 10) ? 0 : p.unit.empty() ? 2 : 1);
    if (area.w < 60 && id == 0 && index < Eq::Timing && index % Eq::Stride == Eq::Shape)
    {
        constexpr const char* compact[]{"Bell", "Low S", "High S", "Lo cut", "Hi cut", "Notch", "Pass", "Tilt", "Phase"};
        label = compact[(size_t) std::lround(v)];
    }
    paint::fillRounded(c, area, 4, field);
    const auto caption = area.w < 56 && p.name == "Channel" ? "Route" : p.name == "Threshold" ? "Thr dB" : p.name == "Dyn range" ? "Dyn dB"
        : p.name == "Freq" ? "Hz" : p.name + (p.unit == "pct" ? " %" : area.w >= 70 && ! p.unit.empty() ? " " + p.unit : "");
    if (area.h < 23 && id == 3)
    {
        constexpr const char* shortNames[]{"Thr", "Ratio", "Atk", "Rel", "Width", "Mono", "Pres", "Air", "Detail", "Punch"};
        text(c, area, shortNames[index] + (" " + label), teal, 9, Align::Centre, true);
    }
    else
    {
        text(c, area.withHeight(area.h * .46f), caption, quiet, area.h < 30 ? 9.f : 10.f, Align::Centre);
        text(c, area.translated(0, area.h * .42f).withHeight(area.h * .54f), label, teal, 11, Align::Centre, true);
    }
    paramHit(area, id, index);
}

void MasteringView::paramHit(Rect area, int id, int index)
{
    auto* d = processor(id);
    if (! d) return;
    const auto& p = d->parameters()[(size_t) index];
    const float v = d->getParameter(index);
    std::string hint = p.name + (! p.choices.empty() ? "  /  Click to choose" : p.isToggle ? "" : "  /  Drag vertically, Shift for fine adjustment");
    if (id == 3 && index == Bus::MonoHz) hint = "Roll off Side below this frequency to center the bass. 0 Hz leaves it untouched";
    if (id == 3 && index == Bus::Presence) hint = "Lift or cut the mids and highs in dB. Focus shifts from 330 Hz to 1.7 kHz in quiet passages";
    if (id == 3 && index == Bus::Air) hint = "Treble shelf above 5 kHz, in dB";
    if (id == 3 && index == Bus::Detail) hint = "Maximum lift for sustained treble, in dB. Backs off on sharp attacks";
    if (id == 3 && index == Bus::Punch) hint = "Bring out bass attacks and ease back on their tails. 0 dB leaves bass dynamics unchanged";
    if (id == 1 && index == Clip::Mix) hint = "Blend aligned dry and clipped audio. The dry signal can exceed the clip ceiling";
    if (id == 1 && index == Clip::Knee) hint = "0% clips hard. Higher values soften the transition into clipping";
    if (id == 2 && index == Limit::Lookahead) hint = "Longer lookahead smooths attacks. Short settings can distort transients";
    if (id == 2 && index == Limit::TruePeak) hint = "Detect peaks between samples at 4×. Verify the exported file";
    if (id == 2 && index == Limit::Adaptive) hint = "Adjust release speed to the amount of gain reduction";
    if (id == 0 && index < Eq::Timing && index % Eq::Stride == Eq::Range)
        hint = "Dynamic range in dB. Negative cuts above threshold, positive boosts, zero keeps the band static";
    hits_.push_back({area, hint,
        [this, id, index, v](const MouseEvent& e) {
            auto* device = processor(id);
            if (! editable() || ! device) return;
            const auto& info = device->parameters()[(size_t) index];
            if (info.isToggle)
            {
                device->setParameter(index, v < .5f ? 1.f : 0.f);
                invalidateScan();
            }
            else if (! info.choices.empty())
                menu(info.choices, (int) std::lround(v), [this, id, index](int i) {
                    if (auto* d2 = processor(id); editable() && d2)
                    {
                        d2->setParameter(index, (float) i);
                        invalidateScan();
                    }
                });
            else drag_ = [this, id, index, v, y = e.y](const MouseEvent& m) {
                auto* current = processor(id);
                if (! editable() || ! current) return;
                const auto& desc = current->parameters()[(size_t) index];
                const float dx = (y - m.y) * (m.shift ? .0006f : .006f);
                const bool logarithmic = desc.minValue > 0 && (desc.unit == "Hz" || desc.name == "Q" || desc.unit == "ms");
                current->setParameter(index, logarithmic ? v * std::pow(desc.maxValue / desc.minValue, dx)
                                                         : v + dx * (desc.maxValue - desc.minValue));
                invalidateScan();
            };
        }});
    if (id == 0 && p.choices.empty() && ! p.isToggle)
    {
        hits_.back().eqNumber = index;
        hits_.back().tip += ". Double-click to type";
    }
}

void MasteringView::stagePreset(int id)
{
    const std::vector<std::string> namesForStage = id == 1 ? std::vector<std::string>{"Hard shave", "Soft round", "Parallel warmth", "Reset"}
        : id == 2 ? std::vector<std::string>{"Transparent", "Punch", "Slow release", "Reset"}
                  : std::vector<std::string>{"Glue", "Wide highs", "Tight bass", "Reset"};
    menu(namesForStage, -1, [this, id, namesForStage](int i) {
        auto* d = processor(id);
        if (! d || ! editable()) return;
        constexpr float presets[3][3][6]{
            {{1, -.3f, 0, 0, 100, 0}, {1.5f, -.5f, 25, 0, 100, -.5f}, {3, -1, 65, 1, 55, -1}},
            {{0, -1.1f, 180, 1, 5, 1}, {1, -2.1f, 90, 1, 1.5f, 1}, {0, -1.1f, 320, 0, 5, 1}},
            {{-14, 1.5f, 30, 150, 100, 0}, {-12, 1.2f, 45, 200, 112, 120}, {-13, 1.4f, 25, 130, 98, 135}}
        };
        // Dynamics presets leave the reference tone intact. Reset clears both.
        const int count = i == 3 ? (int) d->parameters().size() : 6;
        for (int j = 0; j < count; ++j)
            d->setParameter(j, i == 3 ? d->parameters()[(size_t) j].defaultValue : presets[id - 1][i][j]);
        invalidateScan();
        masterStatus_ = namesForStage[(size_t) i] + " applied to Main";
    });
}

void MasteringView::delivery(SkCanvas& c, Rect area)
{
    auto& x = ctx();
    const bool playing = x.transport && x.transport->isPlaying();
    const bool report = whole_ && ! playing;
    const auto& s = report ? analysis_ : snapshot_;
    const bool measured = s.integratedLufs > -70;
    const bool apple = delivery_ == Delivery::Apple, free = delivery_ == Delivery::Free;
    const float limit = free ? 0.f : ! apple && s.integratedLufs > -14 ? -2.f : -1.f;
    const bool tall = area.h >= 520;
    auto heading = area.removeFromTop(23);
    text(c, heading, report ? "Full track" : playing ? "Main · Live" : "Main output", ink, 15, Align::Left, true);
    text(c, heading, measured ? "LRA  " + number(s.loudnessRange) + " LU" : "Idle", quiet, 11, Align::Right);
    const auto meters = area.removeFromTop(tall ? 49.f : 36.f);
    const float values[]{s.integratedLufs, report ? s.beforeLufs : s.shortTermLufs, s.truePeakDb};
    const char* labels[]{report ? "After LUFS" : "LUFS I", report ? "Before LUFS" : "LUFS S", "dBTP"};
    for (int i = 0; i < 3; ++i)
    {
        auto box = cell(meters, i, 3);
        text(c, box.removeFromTop(14), labels[i], quiet, 10, Align::Centre);
        text(c, box, number(values[i]), i == 2 && values[2] > limit ? red : teal, tall ? 20.f : 16.f, Align::Centre, true);
    }
    area.removeFromTop(3);
    auto modes = area.removeFromTop(22);
    button(c, modes.removeFromLeft(modes.w * .30f), "Spotify", ! apple && ! free, [this] { delivery_ = Delivery::Spotify; });
    modes.removeFromLeft(3);
    button(c, modes.removeFromRight(modes.w * .39f), "Free", free, [this] { delivery_ = Delivery::Free; },
           "No platform target. Use the limiter ceiling you set or match the reference loudness");
    modes.removeFromRight(3);
    button(c, modes, "Apple Music", apple, [this] { delivery_ = Delivery::Apple; });
    area.removeFromTop(3);
    text(c, area.removeFromTop(17), free ? "No platform loudness target" : apple ? "24-bit native rate. Check AAC peaks." :
        measured ? "Normal estimate   " + signedDb(engine::spotifyGain(s.integratedLufs, s.truePeakDb))
                 : "Normal playback targets −14 LUFS", quiet, 11);
    if (tall)
    {
        text(c, area.removeFromTop(18), free ? (s.truePeakDb > 0 ? "True peak exceeds 0 dBTP" : "Set your own limiter ceiling") :
             (measured && s.truePeakDb >= limit ? "Lower peaks below " : "Leave room below ") + number(limit, 0) + " dBTP",
             measured && s.truePeakDb > limit ? red : quiet, 11);
        text(c, area.removeFromTop(18), free ? "Reference uses the file’s LUFS." :
             apple ? "Sound Check can change level." : "Extra silence is gated out.", quiet, 11);
        area.removeFromTop(6);
    }
    auto* master = find<Master>(x, mainTrack());
    const bool complete = find<Eq>(x, mainTrack())
        && (master || (find<Clip>(x, mainTrack()) && find<Limit>(x, mainTrack()) && find<Bus>(x, mainTrack())));
    if (! complete)
        button(c, area.removeFromTop(23), "+ Add mastering chain", true, [this] {
            if (editable() && ctx().addMasterDevice) ctx().addMasterDevice(mainTrack(), -1, 0);
        }, "Add missing Main effects with neutral controls in one undo step");
    else if (free)
        text(c, area.removeFromTop(23), "Limiter ceiling   " + signedDb(freeCeiling()), teal, 11, Align::Centre, true);
    else
        button(c, area.removeFromTop(23), "Set ceiling to " + number(limit - .1f) + " dB", false, [this, limit] {
            if (! editable()) return;
            if (auto* m = find<Master>(ctx(), mainTrack())) m->setParameter(m->find("MaxCeiling"), limit - .1f);
            else if (auto* l = find<Limit>(ctx(), mainTrack())) l->setParameter(Limit::Ceiling, limit - .1f);
            else return;
            invalidateScan();
        }, "Add 0.1 dB margin. Verify the exported true peak");
    if (master) return;
    if (! find<Bus>(x, mainTrack()) && ! find<Clip>(x, mainTrack()) && ! find<Limit>(x, mainTrack()))
    {
        area.removeFromTop(19);
        text(c, area.removeFromTop(24), "Sonora Master", ink, 16, Align::Left, true);
        text(c, area.removeFromTop(20), "Available modules", quiet, 11);
        area.removeFromTop(7);
        const float h = std::min(39.f, area.h / 9);
        for (int i = 0; i < Master::moduleCount; ++i)
        {
            auto line = area.removeFromTop(h);
            text(c, line.removeFromLeft(30), "0" + std::to_string(i + 1), colour[i / 3], 10, Align::Centre, true);
            text(c, line, Master::moduleName(i), ink, 12);
            paint::line(c, line.x, line.bottom(), line.right(), line.bottom(), field);
        }
        return;
    }
    const float slot = std::min(165.f, area.h / 3);
    for (int id : {3, 1, 2})
    {
        auto block = area.removeFromTop(slot);
        block.removeFromTop(tall ? 10.f : 5.f);
        auto* device = processor(id);
        const bool active = device && ! device->isBypassed();
        auto row = block.removeFromTop(tall ? 23.f : 19.f);
        if (device)
        {
            button(c, row.removeFromRight(32), active ? "On" : "Off", active, [this, id] {
                if (auto* d = processor(id); d && editable())
                {
                    d->setBypassed(! d->isBypassed());
                    invalidateScan();
                }
            });
            row.removeFromRight(4);
            button(c, row.removeFromRight(62), "Presets ▾", false, [this, id] { stagePreset(id); });
        }
        const std::string name = id == 3 ? "Master Bus" : id == 1 ? "Clipper  4×" : "Limiter";
        text(c, row, name, device ? ink : quiet, 13, Align::Left, true);
        block.removeFromTop(3);
        if (! device)
        {
            const char* desc = id == 3 ? "Tone, compression and stereo width" :
                id == 1 ? "Hard, soft and parallel clipping" : "Stereo link and 4× peak detection";
            text(c, block.removeFromTop(21), desc, quiet, 11);
            continue;
        }
        const auto meter = block.removeFromBottom(tall ? 17.f : 4.f);
        const int rows = id == 3 ? 3 : 2;
        const float height = (block.h + 2) / (float) rows - 2;
        for (int j = 0; j < rows * 3; ++j)
        {
            if (j > 0 && j % 3 == 0) block.removeFromTop(height + 2);
            const bool tone = id == 3 && j >= Bus::Presence;
            param(c, cell(block.withHeight(height), j % 3, tone ? 4 : 3), id, j);
        }
        if (id == 3)
        {
            param(c, cell(block.withHeight(height), 3, 4), id, Bus::Punch);
        }
        const bool showPeak = matched_ && (! x.transport || ! x.transport->isPlaying());
        const float gr = ! active ? 0 : showPeak ? peakReduction_[(size_t) (id - 1)] : reduction_[id - 1];
        auto bar = meter;
        if (tall)
        {
            text(c, bar.removeFromRight(95), (showPeak ? "Max GR " : "GR ") + number(gr) + " dB", gold, 10, Align::Right);
            bar = bar.reduced(0, 7);
        }
        paint::fill(c, bar, field);
        paint::fill(c, bar.withWidth(bar.w * std::min(1.f, gr / 12)), gold);
    }
    if (area.h > 41)
    {
        text(c, area.removeFromBottom(18), "Verify loudness after export.", quiet, 11);
        text(c, area.removeFromBottom(18), whole_ ? (playing ? "Stop to see the full report." : "Play to see live levels.") : "Full track measures the Arrangement.", quiet, 11);
    }
}

// MAS-10. Sonora Master in the right column: nine module chips (lit = on), then the chosen module's switch,
// its parameters a page at a time, and the reduction of the dynamics and the maximizer.
void MasteringView::analyzer(SkCanvas& c, Rect area)
{
    const auto& s = freeze_ ? frozen_ : snapshot_;
    const auto& levels = s.levels;
    paint::fillRounded(c, area, 4, screen);
    area = area.reduced(5, 5);
    auto stereo = area.removeFromRight(std::clamp(area.w * .23f, 81.f, 185.f));
    area.removeFromRight(6);
    auto meters = area.removeFromRight(std::clamp(area.w * .135f, 56.f, 72.f));
    area.removeFromRight(5);
    auto labels = area.removeFromBottom(15);
    labels.removeFromLeft(21);
    auto scale = area.removeFromLeft(21);
    const float unit = area.h < 120 ? 3.f : 4.f;
    const int steps = std::max(1, (int) (area.h / unit));
    area.y += area.h - unit * (float) steps;
    area.h = unit * (float) steps;
    const auto led = [&](Rect rect, float db, float peak, bool output) {
        const int lit = (int) std::lround(std::clamp(1 + db / 60, 0.f, 1.f) * (float) steps);
        const int mark = (int) std::lround((1 + peak / 60) * (float) steps);
        for (int j = 0; j < steps; ++j)
        {
            const float frac = (float) j / (float) steps;
            const auto color = output && frac >= .95f ? 0xffff5145 : output && frac >= .85f ? amber :
                paint::mix(0xff00b586, 0xff66ffec, frac);
            const Rect segment{rect.x, rect.bottom() - unit * (float) (j + 1), rect.w, unit - .8f};
            paint::fill(c, segment, j == mark - 1 ? amber : j < lit ? color : paint::mix(screen, color, .16f));
        }
    };
    for (int db = 0; db >= -60; db -= area.h < 100 ? 20 : 10)
        text(c, {scale.x, std::clamp(area.y - area.h * (float) db / 60 - 6, area.y, area.bottom() - 12), 20, 12},
             std::to_string(db), grey, 9, Align::Centre);
    constexpr const char* hz[]{"25","32","40","50","63","80","100","125","160","200","250","315","400","500","630",
                               "800","1k","1.25k","1.6k","2k","2.5k","3k","4k","5k","6k","8k","10k","12k","16k","20k"};
    const int stride = area.w > 660 ? 1 : area.w > 365 ? 2 : 3;
    for (size_t j = 0; j < levels.bands.size(); ++j)
    {
        auto bar = cell(area, (int) j, 30);
        const float db = powerDb(levels.bands[j]);
        led(bar, db, powerDb(levels.peaks[j]), false);
        if ((int) j % stride == 0)
            text(c, {bar.centreX() - 13, labels.y + 1, 26, 14}, hz[j], grey, 9, Align::Centre);
        hits_.push_back({bar, number(engine::AnalyzerLevels::centres[j], j == 1 ? 1 : 0) + " Hz   " + number(db) + " dBFS RMS", [](const MouseEvent&) {}});
    }
    const auto meterLabels = meters.removeFromBottom(15);
    for (int i = 0; i < 4; ++i)
    {
        const auto ch = (size_t) (i % 2);
        const float peak = powerDb(levels.peak[ch] * levels.peak[ch]);
        led(cell(meters, i, 4), i < 2 ? powerDb(levels.rms[ch]) : peak, peak, true);
    }
    text(c, cell(meterLabels, 0, 2), "RMS", grey, 9, Align::Centre);
    text(c, cell(meterLabels, 1, 2), "Peak", grey, 9, Align::Centre);
    auto correlation = stereo.removeFromBottom(15);
    text(c, correlation, "Corr  " + number(s.correlation, 2), s.correlation < 0 ? 0xffff8676 : mint, 10, Align::Centre);
    const auto strip = stereo.removeFromBottom(5);
    for (int j = 0; j < 40; ++j)
    {
        const float t = (float) j / 39;
        paint::fill(c, {strip.x + strip.w * (float) j / 40, strip.y, strip.w / 40 - .6f, 5},
                    paint::mix(0xffd45236, 0xff0fbb82, t));
    }
    paint::fill(c, {strip.x + (s.correlation + 1) * (strip.w - 2) / 2, strip.y - 1, 2, 7}, white);
    if (stereo.h > 109 && stereo.w > 115)
    {
        for (int j = 0; j < 2; ++j)
        {
            auto line = stereo.removeFromBottom(14);
            text(c, line.removeFromLeft(27), j ? "Peak" : "RMS", grey, 9);
            for (size_t ch = 0; ch < 2; ++ch)
            {
                const float db = powerDb(j ? levels.peak[ch] * levels.peak[ch] : levels.rms[ch]);
                text(c, cell(line, (int) ch, 2), number(db), mint, 10, Align::Centre);
            }
        }
    }
    stereo = stereo.reduced(2, 4);
    const float mid = stereo.centreX(), y = stereo.centreY(), radius = std::min(stereo.w, stereo.h) * .48f;
    paint::fill(c, stereo, 0xff050a10);
    for (float dir : {-1.f, 1.f})
        paint::line(c, mid - radius, y - dir * radius, mid + radius, y + dir * radius, 0xff29444e);
    paint::line(c, mid, stereo.y, mid, stereo.bottom(), 0xff29444e);
    text(c, stereo.withHeight(13), "L", grey, 9);
    text(c, stereo.withHeight(13), "R", grey, 9, Align::Right);
    float scaleFactor = .08f;
    for (const auto& [side, sum] : s.goniometer) scaleFactor = std::max({scaleFactor, std::abs(side), std::abs(sum)});
    for (const auto& [side, sum] : s.goniometer)
        paint::fill(c, {mid - side * radius / scaleFactor, y - sum * radius / scaleFactor, 1.4f, 1.4f}, 0xaa45ffdc);
}

void MasteringView::filterShapes(SkCanvas& c, Rect r)
{
    auto* eq = eqTarget();
    if (! eq) return;
    const auto index = band_ * Eq::Stride + Eq::Shape;
    const auto& labels = eq->parameters()[(size_t) index].choices;
    const int selected = (int) std::lround(eq->getParameter(index));
    constexpr int order[]{Eq::LowCut, Eq::LowShelf, Eq::Bell, Eq::HighShelf, Eq::HighCut, Eq::Notch, Eq::BandPass, Eq::Tilt, Eq::AllPass};
    for (int i = 0; i < (int) std::size(order); ++i)
    {
        const int shape = order[i];
        const auto box = cell(r, i, (int) std::size(order));
        const bool active = selected == shape;
        paint::fillRounded(c, box, 4, active ? bandColor(band_) : field);
        const auto color = active ? screen : ink;
        const auto g = box.reduced(4, 5);
        const auto y = [shape](float x) {
            const float bell = std::exp(-5 * x * x);
            const float shelf = std::tanh(3 * x);
            switch (shape)
            {
                case Eq::LowCut: return .15f + .78f * std::pow(std::max(0.f, -x), 2.f);
                case Eq::HighCut: return .15f + .78f * std::pow(std::max(0.f, x), 2.f);
                case Eq::LowShelf: return .5f + .36f * shelf;
                case Eq::HighShelf: return .5f - .36f * shelf;
                case Eq::Notch: return .1f + .82f * std::exp(-12 * x * x);
                case Eq::BandPass: return .93f - .85f * std::exp(-5 * x * x * x * x);
                case Eq::Tilt: return .5f - .43f * x;
                case Eq::AllPass: return .5f + .38f * std::sin((float) M_PI * x);
                default: return .85f - .76f * bell;
            }
        };
        SkPathBuilder curve;
        curve.moveTo(g.x, g.y + y(-1) * g.h);
        for (int j = 1; j <= 24; ++j)
            curve.lineTo(g.x + g.w * (float) j / 24, g.y + y((float) j / 12 - 1) * g.h);
        SkPaint pen;
        pen.setAntiAlias(true);
        pen.setColor(color);
        pen.setStrokeWidth(1.7f);
        pen.setStyle(SkPaint::kStroke_Style);
        c.drawPath(curve.detach(), pen);
        hits_.push_back({box, labels[(size_t) shape] + "   /   Set shape for band " + std::to_string(band_ + 1),
            [this, shape](const MouseEvent&) {
                if (auto* target = eqTarget(); target && editable())
                {
                    target->setParameter(band_ * Eq::Stride + Eq::Shape, (float) shape);
                    target->setParameter(band_ * Eq::Stride, 1);
                    invalidateScan();
                }
            }});
    }
}

void MasteringView::bandCard(SkCanvas& c, Eq& eq)
{
    const auto point = handles_[(size_t) band_];
    const auto color = bandColor(band_);
    const int k = band_ * Eq::Stride;
    const int type = (int) std::lround(eq.getParameter(k + Eq::Shape));
    const auto choice = [&](int i) {
        return eq.parameters()[(size_t) i].choices[(size_t) std::lround(eq.getParameter(i))];
    };
    const float x = std::clamp(point.centreX() - 117, graph_.x + 5, graph_.right() - 239);
    const auto above = Rect{x, point.y - 73, 234, 61};
    const auto below = Rect{x, point.bottom() + 12, 234, 61};
    const auto score = [&](Rect box) {
        if (box.y < graph_.y + 3 || box.bottom() > graph_.bottom() - 3) return 50;
        return (int) std::count_if(handles_.begin(), handles_.end(), [box](Rect r) {
            return ! r.isEmpty() && box.reduced(-9).contains(r.centreX(), r.centreY());
        });
    };
    bandCard_ = score(above) <= score(below) ? above : below;
    auto body = bandCard_;
    paint::fillRounded(c, body.translated(0, 3), 8, 0x70000000);
    paint::fillRounded(c, body, 8, paint::mix(screen, color, .43f));
    paint::fillRounded(c, body.reduced(1), 7, 0xff1b2531);
    hits_.push_back({body, "Drag a value to edit. Shift for fine adjustments", [](const MouseEvent&) {}});
    body = body.reduced(6, 4);
    auto header = body.removeFromTop(21);
    text(c, header.removeFromLeft(22), std::to_string(band_ + 1), color, 12, Align::Centre, true);
    const auto close = header.removeFromRight(22);
    for (const float slope : {-1.f, 1.f})
        paint::line(c, close.centreX() - 4, close.centreY() - slope * 4, close.centreX() + 4, close.centreY() + slope * 4, grey, 1.6f);
    hits_.push_back({close, "Hide controls. Click the point to reopen.", [this](const MouseEvent&) {
        bandCardOpen_ = false;
        drag_ = {};
    }});
    const auto options = header.removeFromRight(22);
    for (const float offset : {-5.f, 0.f, 5.f})
        paint::fillRounded(c, {options.centreX() + offset - 1.3f, options.centreY() - 1.3f, 2.6f, 2.6f}, 1.3f, white);
    hits_.push_back({options, "Band options", [this](const MouseEvent&) { bandActions(band_); }});
    for (int index : {k + Eq::Shape, k + Eq::Channel})
    {
        const auto box = header.removeFromLeft(index == k + Eq::Shape ? 88.f : header.w);
        text(c, box, choice(index) + "  ▾", white, 11, Align::Centre, true);
        hits_.push_back({box, "Choose " + eq.parameters()[(size_t) index].name, [this, index](const MouseEvent&) {
            auto* target = eqTarget();
            if (! target || ! editable()) return;
            menu(target->parameters()[(size_t) index].choices, (int) std::lround(target->getParameter(index)), [this, index](int selected) {
                if (auto* current = eqTarget(); current && editable())
                {
                    current->setParameter(index, (float) selected);
                    invalidateScan();
                }
            });
        }});
    }
    body.removeFromTop(3);
    const int middle = Eq::hasGain(type) ? k + Eq::Gain : Eq::isCut(type) ? Eq::Slope + band_ : -1;
    const int indices[]{k + Eq::Frequency, middle, k + Eq::Q};
    for (int j = 0; j < 3; ++j)
    {
        if (indices[j] < 0) continue;
        const auto box = middle < 0 ? cell(body, j / 2, 2) : cell(body, j, 3);
        const int index = indices[j];
        const float v = eq.getParameter(index);
        const auto label = index == k + Eq::Frequency ? number(v, v < 100 ? 1 : 0) + " Hz" :
                           index == k + Eq::Gain ? signedDb(v) : index == k + Eq::Q ? "Q  " + number(v, 2) : choice(index) + " dB/oct";
        paint::fillRounded(c, box, 4, screen);
        text(c, box, label, color, 11, Align::Centre, true);
        // Use the exact parameter gesture of the inspector below the plot.
        paramHit(box, 0, index);
    }
}

int MasteringView::bandAt(const MouseEvent& e) const
{
    if (handles_[(size_t) band_].contains(e.x, e.y)) return band_;
    for (int b = Eq::Bands - 1; b >= 0; --b)
        if (handles_[(size_t) b].contains(e.x, e.y)) return b;
    return -1;
}

void MasteringView::bandActions(int b)
{
    auto* eq = eqTarget();
    if (! eq || ! editable()) return;
    const int k = b * Eq::Stride;
    const bool gain = Eq::hasGain((int) std::lround(eq->getParameter(k + Eq::Shape)));
    const bool upward = eq->getParameter(k + Eq::Frequency) <= 10000;
    const bool stereo = eq->getParameter(k + Eq::Channel) < .5f;
    bool space = false;
    for (int i = 0; i < Eq::Bands; ++i) space |= eq->getParameter(i * Eq::Stride) < .5f;
    std::vector<std::string> commands{"Remove band", "Reset Q"};
    if (gain)
    {
        commands.push_back("Invert gain and range");
        commands.push_back(std::abs(eq->getParameter(k + Eq::Range)) > .01f ? "Make static" : "Make dynamic (−3 dB)");
    }
    if (space)
    {
        commands.push_back(upward ? "Duplicate one octave up" : "Duplicate one octave down");
        if (stereo)
        {
            commands.push_back("Split into Mid and Side");
            commands.push_back("Split into Left and Right");
        }
    }
    menu(commands, -1, [this, b, k, gain, upward](int action) {
        auto* d = eqTarget();
        if (! d || ! editable() || d->getParameter(k) < .5f) return;
        if (action == 0) d->setParameter(k, 0);
        else if (action == 1) d->setParameter(k + Eq::Q, .707f);
        else if (gain && action == 2)
        {
            for (int p : {Eq::Gain, Eq::Range}) d->setParameter(k + p, -d->getParameter(k + p));
        }
        else if (gain && action == 3)
            d->setParameter(k + Eq::Range, std::abs(d->getParameter(k + Eq::Range)) > .01f ? 0.f : -3.f);
        else
        {
            const int copy = action - (gain ? 4 : 2);
            for (int i = 0; i < Eq::Bands; ++i)
            {
                const int dest = i * Eq::Stride;
                if (d->getParameter(dest) >= .5f) continue;
                for (int j = 1; j < Eq::Stride; ++j) d->setParameter(dest + j, d->getParameter(k + j));
                for (int j = 0; j < 2; ++j) d->setParameter(Eq::Timing + i * 2 + j, d->getParameter(Eq::Timing + b * 2 + j));
                d->setParameter(Eq::Slope + i, d->getParameter(Eq::Slope + b));
                if (copy == 0)
                    d->setParameter(dest + Eq::Frequency, d->getParameter(k + Eq::Frequency) * (upward ? 2.f : .5f));
                else
                {
                    d->setParameter(k + Eq::Channel, copy == 1 ? 1.f : 3.f);
                    d->setParameter(dest + Eq::Channel, copy == 1 ? 2.f : 4.f);
                }
                d->setParameter(dest, 1);
                bandCardOpen_ = true;
                band_ = i;
                break;
            }
        }
        invalidateScan();
    });
}

void MasteringView::plot(SkCanvas& c, Rect area)
{
    auto* eq = eqTarget();
    const auto* ref = ! editor_ && ctx().referencePlayer ? ctx().referencePlayer->file() : nullptr;
    const auto& profile = whole_ ? analysis_.profile : snapshot_.profile;
    auto section = area.removeFromBottom(editor_ ? 0.f : std::max(148.f, area.h * .39f));
    handles_.fill({});
    bandCard_ = {};
    auto heading = area.removeFromTop(editor_ ? 28.f : 24.f);
    if (eq)
        button(c, heading.removeFromRight(45), eq->isBypassed() ? "Off" : "On", ! eq->isBypassed(), [this] {
            if (auto* d = eqTarget(); d && editable())
            {
                d->setBypassed(! d->isBypassed());
                invalidateScan();
            }
        });
    if (eq)
    {
        heading.removeFromRight(5);
        button(c, heading.removeFromRight(62), "±" + number(eqScale_, 0) + " dB", false, [this] {
            menu({"±3 dB", "±6 dB", "±12 dB", "±18 dB"}, eqScale_ < 4 ? 0 : eqScale_ < 7 ? 1 : eqScale_ < 13 ? 2 : 3, [this](int i) {
                constexpr float scales[]{3, 6, 12, 18};
                eqScale_ = scales[i];
            });
        }, "Set the vertical EQ display range. Gain settings stay unchanged");
    }
    text(c, heading.removeFromLeft(editor_ ? 88 : 123), editor_ ? "Master EQ" : "Main • Master EQ", ink, 14, Align::Left, true);
    if (editor_ && eq)
    {
        heading.removeFromRight(5);
        button(c, heading.removeFromRight(61), holdEq_ ? "Resume" : "Freeze", holdEq_, [this] { holdEq_ = ! holdEq_; },
               "Freeze both spectra while editing. Audio keeps playing");
        heading.removeFromRight(5);
        button(c, heading.removeFromRight(48), "Post", showOutput_, [this] { showOutput_ = ! showOutput_; }, "Show output spectrum in turquoise");
        heading.removeFromRight(3);
        button(c, heading.removeFromRight(48), "Pre", showInput_, [this] { showInput_ = ! showInput_; }, "Show input spectrum in blue");
        if (heading.w > 300) filterShapes(c, heading.removeFromRight(290).reduced(9, 0));
        if (heading.w > 335)
            text(c, heading.removeFromRight(223), "Double-click to add   ·   Scroll for Q", quiet, 11, Align::Centre);
        if (auto site = ProFaceWindowView::find(ctx(), *editor_))
            text(c, heading.reduced(8, 0), ctx().trackDisplayName(site->track), teal, 12, Align::Left, true);
    }
    else
    {
        text(c, heading.removeFromLeft(62), whole_ ? "Full avg" : "Main avg", teal, 11, Align::Centre);
        if (ref) text(c, heading.removeFromLeft(53), "Ref avg", gold, 11, Align::Centre);
        if (! eq)
            button(c, heading.removeFromRight(126), "+ Add Master EQ", true, [this] {
                if (editable() && ctx().addMasterDevice) ctx().addMasterDevice(mainTrack(), -2, 0);
            }, "Insert the 24-band dynamic EQ on Main");
        else if (heading.w > 234) filterShapes(c, heading.removeFromRight(std::min(286.f, heading.w)).reduced(6, 0));
        else if (heading.w > 105) text(c, heading, "Double-click to add", quiet, 10, Align::Centre);
    }
    area.removeFromTop(6);
    auto controls = area.removeFromBottom(eq ? 76.f : 40.f);
    auto axis = area.removeFromBottom(20);
    graph_ = area.reduced(0, 2);
    paint::fillRounded(c, graph_, 5, screen);
    const auto px = [&](float hz) { return graph_.x + graph_.w * xAt(hz); };
    const auto py = [&](float db) { return graph_.centreY() - graph_.h * std::clamp(db, -eqScale_, eqScale_) / (2 * eqScale_); };
    for (float hz : {20.f, 50.f, 100.f, 200.f, 500.f, 1000.f, 2000.f, 5000.f, 10000.f, 20000.f})
    {
        const auto x = px(hz);
        paint::line(c, x, graph_.y, x, graph_.bottom(), 0xff202f3b);
        text(c, {std::clamp(x - 15, axis.x, axis.right() - 30), axis.y, 30, axis.h},
             hz >= 1000 ? number(hz / 1000, 0) + "k" : number(hz, 0), quiet, 10, Align::Centre);
    }
    const int stepDb = (int) eqScale_ / 3;
    for (int db = -2 * stepDb; db <= 2 * stepDb; db += stepDb)
    {
        const auto y = py((float) db);
        paint::line(c, graph_.x, y, graph_.right(), y, db == 0 ? 0xff58677a : 0xff2b3442);
        text(c, {graph_.x + 3, y - 14, 30, 14}, std::to_string(db), grey, 10);
    }
    if (profile.audible || ref || editor_)
        for (int db = -15; db >= -75; db -= 15)
        {
            const auto y = graph_.y - graph_.h * (float) db / 90;
            text(c, {graph_.right() - 35, y - 14, 32, 14}, std::to_string(db), mint, 10, Align::Right);
        }
    const auto trace = [&](const Profile::Curve& points, float db, SkColor color) {
        SkPathBuilder path;
        path.moveTo(graph_.x, graph_.bottom());
        for (size_t i = 0; i < points.size(); ++i)
        {
            const float x = graph_.x + graph_.w * (float) i / (Profile::bins - 1);
            const float y = graph_.bottom() - graph_.h * std::clamp((powerDb(points[i]) + db + 90) / 90, 0.f, 1.f);
            path.lineTo(x, y);
        }
        path.lineTo(graph_.right(), graph_.bottom());
        const auto shape = path.detach();
        const SkPoint axisPoints[]{{0, graph_.y}, {0, graph_.bottom()}};
        const SkColor shade[]{paint::withAlpha(color, 104), paint::withAlpha(color, 8)};
        SkPaint pen;
        pen.setAntiAlias(true);
        pen.setShader(SkGradientShader::MakeLinear(axisPoints, shade, nullptr, 2, SkTileMode::kClamp));
        c.drawPath(shape, pen);
        pen.setShader(nullptr);
        pen.setColor(color);
        pen.setStyle(SkPaint::kStroke_Style);
        pen.setStrokeWidth(1.5f);
        c.drawPath(shape, pen);
    };
    if (eqSpectrum_)
    {
        const auto display = [&](const dsp::DeviceSpectrum& analyzer, SkColor color) {
            SkPathBuilder curve;
            curve.moveTo(graph_.x, graph_.bottom());
            const auto& points = analyzer.curve();
            for (size_t i = 0; i < points.size(); ++i)
            {
                const float x = px(dsp::SpectrumAnalyzer::curveFrequency((int) i));
                const float y = graph_.bottom() - graph_.h * std::clamp((points[i] + 90) / 90, 0.f, 1.f);
                curve.lineTo(x, y);
            }
            curve.lineTo(graph_.right(), graph_.bottom());
            SkPaint pen;
            pen.setAntiAlias(true);
            pen.setColor(paint::withAlpha(color, 42));
            c.drawPath(curve.snapshot(), pen);
            pen.setStyle(SkPaint::kStroke_Style);
            pen.setStrokeWidth(1.3f);
            pen.setColor(color);
            c.drawPath(curve.detach(), pen);
        };
        c.save();
        c.clipRect(graph_.sk());
        if (showInput_) display(*inputSpectrum_, 0xff789cd2);
        if (showOutput_) display(*eqSpectrum_, 0xff54c6c3);
        c.restore();
    }
    else
    {
        if (snapshot_.profile.frames) trace(snapshot_.profile.current, 0, 0xff426987);
        if (profile.audible) trace(profile.mean, 0, mint);
        if (ref) trace(ref->profile.mean, trim_, amber);
    }
    if (eq)
    {
        const auto mode = std::lround(eq->getParameter(band_ * Eq::Stride + Eq::Channel));
        constexpr int samples = 400;
        std::array<float, samples + 1> sum{};
        const auto xPos = [&](int i) { return graph_.x + graph_.w * (float) i / samples; };
        const auto rate = snapshot_.sampleRate;
        SkPaint pen;
        pen.setAntiAlias(true);
        for (int b = 0; b < Eq::Bands; ++b)
        {
            const int k = b * Eq::Stride;
            if (eq->getParameter(k) < .5f) continue;
            const auto route = std::lround(eq->getParameter(k + Eq::Channel));
            const bool included = ! route || route == mode;
            const auto band = eq->response(b, rate, eq->dynamicGain(b));
            const bool selected = band_ == b;
            const auto tint = eq->isBypassed() || ! included ? grey : bandColor(b);
            SkPathBuilder curve;
            for (int i = 0; i <= samples; ++i)
            {
                const auto magnitude = band.magnitudeAt(hzAt((float) i / samples), rate);
                const float db = (float) (20 * std::log10(std::max(1.e-8, magnitude)));
                if (included) sum[(size_t) i] += db;
                if (i) curve.lineTo(xPos(i), py(db));
                else curve.moveTo(graph_.x, py(db));
            }
            pen.setStyle(SkPaint::kStroke_Style);
            pen.setColor(paint::withAlpha(tint, selected ? 210 : 100));
            pen.setStrokeWidth(selected ? 1.6f : 1.f);
            c.drawPath(curve.snapshot(), pen);
            curve.lineTo(graph_.right(), graph_.centreY());
            curve.lineTo(graph_.x, graph_.centreY());
            curve.close();
            pen.setStyle(SkPaint::kFill_Style);
            pen.setColor(paint::withAlpha(tint, selected ? 74 : 30));
            c.drawPath(curve.detach(), pen);
        }
        SkPathBuilder total;
        total.moveTo(graph_.x, py(sum[0]));
        for (int i = 1; i <= samples; ++i) total.lineTo(xPos(i), py(sum[(size_t) i]));
        pen.setStyle(SkPaint::kStroke_Style);
        pen.setStrokeWidth(2.1f);
        pen.setColor(eq->isBypassed() ? grey : 0xffffd471);
        c.drawPath(total.detach(), pen);
        auto bands = controls.removeFromTop(22);
        const int page = band_ / 12;
        const bool all = editor_ && bands.w > 860;
        if (! all) button(c, bands.removeFromRight(52), page ? "1–12" : "13–24", false, [this, page] { band_ = page ? 0 : 12; }, "Switch EQ band bank");
        // A split pair starts at the same frequency and gain. The numbered
        // selector brings either half to the front for the next drag.
        for (int orderIndex = 0; orderIndex < Eq::Bands; ++orderIndex)
        {
            const int b = orderIndex == Eq::Bands - 1 ? band_ : orderIndex >= band_ ? orderIndex + 1 : orderIndex;
            const int k = b * Eq::Stride;
            const bool on = eq->getParameter(k) >= .5f;
            if (all || b / 12 == page)
            {
                const auto slot = cell(bands, all ? b : b % 12, all ? 24 : 12);
                const auto tint = bandColor(b);
                const bool selected = band_ == b;
                paint::fillRounded(c, slot, 4, selected ? tint : on ? screen : field);
                text(c, slot, std::to_string(b + 1), selected ? screen : on ? tint : quiet, 11, Align::Centre, true);
                hits_.push_back({slot, "Select EQ band " + std::to_string(b + 1), [this, b](const MouseEvent&) { band_ = b; bandCardOpen_ = true; }});
            }
            if (! on) continue;
            const float x = px(eq->getParameter(k + Eq::Frequency));
            const float gain = Eq::hasGain((int) std::lround(eq->getParameter(k + Eq::Shape))) ? eq->getParameter(k + Eq::Gain) : 0.f;
            const float y = py(gain);
            const auto tint = bandColor(b);
            const float range = eq->getParameter(k + Eq::Range);
            if (Eq::hasGain((int) std::lround(eq->getParameter(k + Eq::Shape))) && std::abs(range) > .01f)
            {
                paint::line(c, x, y, x, py(gain + range), paint::withAlpha(tint, 155), 3);
                paint::line(c, x - 4, py(gain + range), x + 4, py(gain + range), tint, 2);
                paint::line(c, x, y, x, py(gain + eq->dynamicGain(b)), white, 3);
            }
            Rect point{std::clamp(x - 9, graph_.x, std::max(graph_.x, graph_.right() - 18)),
                       std::clamp(y - 9, graph_.y, std::max(graph_.y, graph_.bottom() - 18)), 18, 18};
            handles_[(size_t) b] = point;
            const bool selected = band_ == b;
            if (selected) paint::fillRounded(c, {point.x - 5, point.y - 5, 28, 28}, 14, paint::withAlpha(tint, 76));
            paint::fillRounded(c, point, 9, selected ? white : screen);
            paint::fillRounded(c, point.reduced(1.5f), 8, tint);
            text(c, point, std::to_string(b + 1), screen, 10, Align::Centre, true);
            hits_.push_back({point, "Drag to tune. Shift for fine movement. Scroll for Q. Right-click for options", [this, b](const MouseEvent& down) {
                auto* target = eqTarget();
                if (! target) return;
                band_ = b;
                bandCardOpen_ = true;
                const int id = b * Eq::Stride;
                const float startX = xAt(target->getParameter(id + Eq::Frequency));
                const float startDb = target->getParameter(id + Eq::Gain);
                drag_ = [this, id, down, startX, startDb](const MouseEvent& e) {
                    if (auto* d = eqTarget(); d && editable())
                    {
                        const float scale = down.shift ? .12f : 1;
                        d->setParameter(id + Eq::Frequency, hzAt(startX + scale * (e.x - down.x) / graph_.w));
                        if (Eq::hasGain((int) std::lround(d->getParameter(id + Eq::Shape))))
                            d->setParameter(id + Eq::Gain, startDb + scale * 2 * eqScale_ * (down.y - e.y) / graph_.h);
                        invalidateScan();
                    }
                };
            }});
        }
        if (bandCardOpen_ && graph_.h > 164 && graph_.w > 354 && ! handles_[(size_t) band_].isEmpty()) bandCard(c, *eq);
        controls.removeFromTop(4);
        const auto row = controls.removeFromTop(39);
        const int type = (int) std::lround(eq->getParameter(band_ * Eq::Stride + Eq::Shape));
        constexpr int order[]{Eq::Enabled, Eq::Shape, Eq::Frequency, Eq::Q, Eq::Channel, Eq::Gain, Eq::Threshold, Eq::Range};
        const int n = Eq::hasGain(type) ? 10 : Eq::isCut(type) ? 6 : 5;
        for (int i = 0; i < n; ++i)
        {
            const int index = i == 5 && Eq::isCut(type) ? Eq::Slope + band_ :
                              i < 8 ? band_ * Eq::Stride + order[i] : Eq::Timing + 2 * band_ + i - 8;
            param(c, cell(row, i, n), 0, index);
        }
    }
    else text(c, controls, "Double-click to insert a band   /   24 bands   /   Dynamic and Mid–Side", quiet, 12, Align::Centre);

    if (editor_) return;
    auto history = section.removeFromTop(22);
    button(c, history.removeFromLeft(90), "Analyzer", ! history_, [this] { history_ = false; freeze_ = false; });
    history.removeFromLeft(4);
    button(c, history.removeFromLeft(104), "Spectrogram", history_, [this] { history_ = true; freeze_ = false; });
    button(c, history.removeFromRight(60), freeze_ ? "Resume" : "Freeze", freeze_, [this] {
        if (! freeze_) frozen_ = snapshot_;
        freeze_ = ! freeze_;
    }, "Freeze the lower display. Loudness measurement continues");
    const bool detailed = detailedBands_ && (tracksPage_ || whole_);
    if (history.w > 155)
    {
        const bool delta = detailed && ref && ref->profile.audible && profile.audible;
        text(c, history, delta ? "Below   ·   Mix − Ref" : history_ ? "Main   /   −85 to −5 dB" : "Main   /   ⅓ octave   /   L + R",
             quiet, 11, Align::Centre);
    }
    section.removeFromTop(6);
    auto deltas = section.removeFromBottom(detailed ? 32 : 23);
    if (history_)
    {
        paint::fillRounded(c, section, 4, screen);
        if (spectrogram_) c.drawImageRect(spectrogram_, section.sk(), SkSamplingOptions(SkFilterMode::kLinear));
        if (! profile.audible) text(c, section, "Waiting for Main audio", grey, 12, Align::Centre);
        for (float hz : {50.f, 1000.f, 10000.f})
            text(c, {section.x + 4, section.bottom() - section.h * xAt(hz) - 7, 32, 14},
                 hz < 100 ? "50" : hz < 2000 ? "1k" : "10k", white, 10);
    }
    else analyzer(c, section);
    if (detailed)
    {
        const bool compare = ref && ref->profile.audible && profile.audible;
        for (size_t i = 0; i < model::masterCentres.size(); ++i)
        {
            auto box = cell(deltas, (int) i, (int) model::masterCentres.size());
            const auto tint = colour[i < 2 ? 0 : i < 6 ? 1 : 2];
            const std::string hz = model::masterLabels[i];
            const auto value = compare && std::min(profile.points[i], ref->profile.points[i]) > 1.e-9f ?
                signedDb(powerDb(profile.points[i]) - powerDb(ref->profile.points[i]) - trim_) : "—";
            const auto tip = std::to_string((int) model::masterCentres[i]) + " Hz   /   " +
                (compare ? "Mix minus reference with monitor trim   " + value : "Automatic EQ point " + std::to_string(i + 1));
            hits_.push_back({box, tip, [this, i](const MouseEvent&) { band_ = (int) i; }});
            if (eq && band_ == (int) i)
                paint::fillRounded(c, box.reduced(0, 1), 3, paint::mix(base, field, .62f));
            text(c, box.removeFromTop(17), hz + (box.w >= 62 ? " Hz" : ""), tint, 10, Align::Centre, true);
            text(c, box, compare ? value : "EQ " + std::to_string(i + 1), quiet, box.w < 56 ? 9 : 10, Align::Centre);
        }
        return;
    }
    for (size_t i = 0; i < 3; ++i)
    {
        std::string delta = i == 0 ? "20–160 Hz" : i == 1 ? "160 Hz–4 kHz" : "4–20 kHz";
        if (ref && ref->profile.audible && profile.audible)
            delta = std::min(profile.energy[i], ref->profile.energy[i]) < 1.e-9f ? "Mix−Ref  —"
                : "Mix−Ref  " + signedDb(powerDb(profile.energy[i]) - powerDb(ref->profile.energy[i]) - trim_);
        text(c, cell(deltas, (int) i, 3), std::string(names[i]) + "   " + delta, colour[i], 11, Align::Centre);
    }
}

void MasteringView::mouseMove(const MouseEvent& e)
{
    tooltip.clear();
    if (graph_.contains(e.x, e.y))
        tooltip = number(hzAt((e.x - graph_.x) / graph_.w), 0) + " Hz   /   EQ "
            + signedDb(2 * eqScale_ * (graph_.centreY() - e.y) / graph_.h)
            + "   /   Spectrum " + number(90 * (e.y - graph_.y) / -graph_.h) + " dBFS";
    for (const auto& h : hits_) if (h.area.contains(e.x, e.y)) tooltip = h.tip;
}

void MasteringView::mouseDown(const MouseEvent& e)
{
    drag_ = {};
    if (e.right)
    {
        const int b = bandAt(e);
        if (b >= 0 && ! bandCard_.contains(e.x, e.y)) { band_ = b; bandActions(b); repaint(); }
        return;
    }
    for (auto i = hits_.rbegin(); i != hits_.rend(); ++i)
        if (i->area.contains(e.x, e.y))
        {
            auto action = i->press;
            action(e);
            repaint();
            return;
        }
}

void MasteringView::mouseDrag(const MouseEvent& e)
{
    if (drag_) { drag_(e); repaint(); }
}

void MasteringView::mouseDoubleClick(const MouseEvent& e)
{
    if (! editor_ && e.y >= height() - 10 - overviewHeight()) { mouseDown(e); return; }
    if (e.right || ! editable()) return;
    for (auto i = hits_.rbegin(); i != hits_.rend(); ++i)
    {
        if (i->eqNumber < 0 || ! i->area.contains(e.x, e.y)) continue;
        auto* eq = eqTarget();
        if (! eq) return;
        const int index = i->eqNumber;
        const auto& desc = eq->parameters()[(size_t) index];
        const auto unit = valueUnitFromName(desc.unit);
        const auto current = number(eq->getParameter(index), 3) + (desc.unit.empty() ? "" : " " + desc.unit);
        beginValueEntry(*this, i->area, current, [this, index, unit, song = ctx().song](const std::string& input) {
            auto* d = eqTarget();
            if (! d || ctx().song != song || ! editable()) return;
            const auto v = readValue(input, unit);
            if (! v || ! std::isfinite(v->value) || (v->unitWritten && v->unit != unit)) return;
            d->setParameter(index, (float) v->value);
            invalidateScan();
            repaint();
        });
        return;
    }
    if (! graph_.contains(e.x, e.y) || bandCard_.contains(e.x, e.y)) return;
    if (eqTarget())
    {
        const int b = bandAt(e);
        if (b >= 0)
        {
            bandCardOpen_ = true;
            band_ = b;
            drag_ = {};
            repaint();
            return;
        }
    }
    if (! editor_ && ! eqTarget() && ctx().addMasterDevice) ctx().addMasterDevice(mainTrack(), -2, 0);
    if (auto* eq = eqTarget())
        for (int i = 0; i < Eq::Bands; ++i)
            if (eq->getParameter(i * Eq::Stride) < .5f)
            {
                const int k = i * Eq::Stride;
                bandCardOpen_ = true;
                band_ = i;
                eq->setParameter(Eq::Slope + i, 0);
                eq->setParameter(Eq::Timing + 2 * i, 5);
                eq->setParameter(Eq::Timing + 2 * i + 1, 120);
                eq->setParameter(k + Eq::Threshold, -24);
                eq->setParameter(k + Eq::Shape, 0);
                eq->setParameter(k + Eq::Channel, 0);
                eq->setParameter(k + Eq::Range, 0);
                eq->setParameter(k + Eq::Q, 1);
                eq->setParameter(k + Eq::Frequency, hzAt((e.x - graph_.x) / graph_.w));
                eq->setParameter(k + Eq::Gain, 2 * eqScale_ * (graph_.centreY() - e.y) / graph_.h);
                eq->setParameter(k, 1);
                invalidateScan();
                repaint();
                break;
            }
}

bool MasteringView::mouseWheel(const MouseEvent& e)
{
    if (page_ == Page::Mix && reviewSection_ >= 0 && tracks_.contains(e.x, e.y)) sectionScroll_ += e.wheelDeltaY > 0 ? -2 : 2;
    else if (page_ == Page::Mix && tracks_.contains(e.x, e.y)) mixScroll_ += e.wheelDeltaY > 0 ? -2 : 2;
    else if (tracks_.contains(e.x, e.y)) scroll_ += e.wheelDeltaY > 0 ? -2 : 2;
    else if (graph_.contains(e.x, e.y) && editable())
    {
        if (auto* eq = eqTarget())
        {
            const int b = bandAt(e);
            if (b >= 0 && ! bandCard_.contains(e.x, e.y)) band_ = b;
            const int k = band_ * Eq::Stride;
            const int type = (int) std::lround(eq->getParameter(k + Eq::Shape));
            if (e.alt && Eq::isCut(type))
                eq->setParameter(Eq::Slope + band_, eq->getParameter(Eq::Slope + band_) + (e.wheelDeltaY > 0 ? 1.f : -1.f));
            else if (e.alt && Eq::hasGain(type))
                eq->setParameter(k + Eq::Range, eq->getParameter(k + Eq::Range) + (e.wheelDeltaY > 0 ? .5f : -.5f));
            else
            {
                const float factor = e.shift ? 1.02f : 1.1f;
                eq->setParameter(k + Eq::Q, eq->getParameter(k + Eq::Q) * (e.wheelDeltaY > 0 ? factor : 1 / factor));
            }
            invalidateScan();
        }
    }
    else return false;
    repaint();
    return true;
}
} // namespace sonora::ui
