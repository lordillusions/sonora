#pragma once
#include "ui/views/SonoraMasterFace.h"
#include "ui/UiContext.h"
#include "ui/Widget.h"
#include "engine/MasterMonitor.h"
#include "engine/MasteringAssistant.h"
#include "engine/MasterScan.h"
#include "dsp/DeviceSpectrum.h"
#include "devices/native/Mastering.h"
#include "devices/native/SonoraMaster.h"
#include "include/core/SkImage.h"
#include <juce_gui_basics/juce_gui_basics.h>

namespace sonora::engine { class ControlBank; }
namespace sonora::ui
{
class MasteringView final : public Widget
{
public:
    ~MasteringView() override;
    void start();
    void layout() override;
    enum class Page { Master, Mix, Links, Tools };
    void showPage(Page);
    void showMixCheck(const engine::MasterScanResult&);
    void openEq(const UiContext::WavetableKey&);
    void leave();
    void paint(SkCanvas&, const Theme&) override;
    void tick() override;
    void mouseDown(const MouseEvent&) override;
    void mouseMove(const MouseEvent&) override;
    void mouseDrag(const MouseEvent&) override;
    void mouseDoubleClick(const MouseEvent&) override;
    bool mouseWheel(const MouseEvent&) override;
    void mouseUp(const MouseEvent&) override { drag_ = {}; }

private:
    struct Load
    {
        std::atomic<bool> cancelled{false}, done{false};
        std::unique_ptr<engine::MasterReference> file;
    };
    struct Hit
    {
        Rect area;
        std::string tip;
        std::function<void(const MouseEvent&)> press;
        int eqNumber = -1;
    };
    void mixCheck(SkCanvas&, Rect);
    void sectionReview(SkCanvas&, Rect);
    void selectSection(int);
    int passageSlot(int track, int section) const;
    void showAppliedGain(SkCanvas&, Rect, int track, int slot);
    bool subReview_ = false;
    void confirmCleanup(engine::MixCleanup);
    int deviceCount(engine::MixCleanup) const;
    using GainKey = std::pair<int, int>; // warning (-1, index) or (passage & mode, track)
    std::map<GainKey, float> gains_;
    float gainFor(GainKey, float) const;
    void gainEditor(SkCanvas&, Rect, GainKey, float);
    std::vector<engine::MixAdjustment> pendingMix(int only = -1) const;
    void applySuggestions(int only = -1);
    int reviewSection_ = -1, sectionScroll_ = 0;
    void seek(double beat);
    void overview(SkCanvas&, Rect);
    float overviewHeight() const { return height() > 670 ? 100.f : 70.f; }
    void buildOverview(double end);
    std::vector<float> clipOverview_;
    double overviewEnd_ = 0, retryOverview_ = 0;
    uint64_t overviewVersion_ = 0;
    std::string linkStatus_, masterStatus_;
    int lastToneCount_ = -1, lastMixCount_ = -1;
    void monitorMenu();
    void scanMix(bool links = false);
    void suggestLinks(bool eight);
    bool rawLinks_ = false;
    Page page_ = Page::Master;
    SonoraMasterFace* face_ = nullptr;
    devices::SonoraMaster* boundMaster_ = nullptr;
    int boundIndex_ = -1;
    int mixSelected_ = 0, mixScroll_ = 0, mixPair_ = 0;
    bool warnings_ = true, eight_ = false;
    engine::MixReport mix_;
    std::vector<std::string> channelNames_;
    struct Finding
    {
        std::string title, evidence, advice;
        int track = -1, pair = -1, section = -1;
        float trim = 0;
        bool sub = false;
        bool skipped = false;
    };
    std::vector<Finding> findings_;
    bool mixCurrent() const;
    int findingSlot(const Finding&) const;
    float mixRange_ = 0;
    uint64_t mixStructure_ = 0;
    const model::Song* mixSong_ = nullptr;
    int skippedFx_ = 0;
    std::string mixNotice_;
    void listen();
    void scan(bool match, bool preset = false);
    void receiveScan(const engine::MasterScanResult&);
    void audition(engine::MasterComparison::Mode);
    void clearScan();
    void invalidateScan() { if (whole_) reset(); }
    float freeCeiling() const;
    enum class Delivery { Spotify, Apple, Free };
    Delivery delivery_ = Delivery::Spotify;
    engine::MasterComparison::Mode audition_ = engine::MasterComparison::Direct;
    engine::MasterComparison::Trims trims_;
    bool whole_ = false, matched_ = false, matchedFile_ = false;
    bool tracksPage_ = false, useFile_ = false;
    bool detailedBands_ = false;
    engine::ProjectBalance project_;
    const engine::MasterReference* shownFile_ = nullptr;
    std::optional<UiContext::WavetableKey> editor_;
    void referenceCard(SkCanvas&, Rect);
    float targetLufs_ = -200;
    std::array<float, 3> peakReduction_{};
    float requestedCeiling_ = 0, appliedCeiling_ = 0;
    uint64_t scanVersion_ = 0;
    void endListen(bool keep);
    void bypass();
    void analyzer(SkCanvas&, Rect);
    void assistant(SkCanvas&, Rect&);
    void stagePreset(int id);
    std::shared_ptr<int> lifetime_ = std::make_shared<int>(0);
    devices::MasterEq* eqTarget() const;
    devices::DeviceProcessor* processor(int id) const;
    SkColor base{}, panel{}, field{}, ink{}, quiet{}, teal{}, gold{}, red{}, accent{}, colour[3]{};
    bool history_ = false, listening_ = false, analyzed_ = false;
    int style_ = 0;
    std::unique_ptr<dsp::DeviceSpectrum> eqSpectrum_, inputSpectrum_;
    bool showInput_ = true, showOutput_ = true, holdEq_ = false;
    float eqScale_ = 18;
    std::array<Rect, devices::MasterEq::Bands> handles_{};
    Rect bandCard_;
    bool bandCardOpen_ = true;
    int bandAt(const MouseEvent&) const;
    void bandActions(int);
    void filterShapes(SkCanvas&, Rect);
    void bandCard(SkCanvas&, devices::MasterEq&);
    uint32_t pass_ = 0;
    uint64_t structure_ = 0, resetSerial_ = 0;
    std::weak_ptr<engine::ControlBank> listeningBank_;
    std::vector<int> suggestions_;
    void menu(const std::vector<std::string>&, int, std::function<void(int)>);
    engine::MonitorSnapshot analysis_, frozen_;
    float progress_ = 0;
    double correlationSum_ = 0;
    uint64_t counted_ = 0;
    void choose();
    void reset();
    void groups(SkCanvas&, Rect);
    void plot(SkCanvas&, Rect);
    void delivery(SkCanvas&, Rect);
    void button(SkCanvas&, Rect, std::string, bool, std::function<void()>, std::string tip = {});
    void param(SkCanvas&, Rect, int processor, int index);
    void paramHit(Rect, int id, int index);
    void updateHistory();
    int mainTrack() const;
    bool editable() const;
    std::unique_ptr<juce::FileChooser> picker_;
    std::shared_ptr<Load> load_;
    std::unique_ptr<juce::ThreadPool> pool_;
    engine::MonitorSnapshot snapshot_;
    uint64_t lastFrame_ = 0;
    static constexpr int columns = 300;
    std::vector<SkColor> pixels_;
    sk_sp<SkImage> spectrogram_;
    bool freeze_ = false, match_ = true;
    std::vector<Hit> hits_;
    std::function<void(const MouseEvent&)> drag_;
    Rect graph_, tracks_;
    int scroll_ = 0, band_ = 0;
    float trim_ = 0, reduction_[3]{};
    std::string notice_;
};
} // namespace sonora::ui
