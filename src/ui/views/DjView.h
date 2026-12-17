#pragma once
#include "engine/DjMixer.h"
#include "ui/Widget.h"
#include <unordered_set>
#include <deque>
#include <mutex>
#include <juce_gui_basics/juce_gui_basics.h>

namespace sonora::ui
{
class DjView final : public Widget
{
public:
    DjView();
    ~DjView() override;
    void layout() override;
    void mouseDoubleClick(const MouseEvent&) override;
    void paint(SkCanvas&, const Theme&) override;
    void tick() override;
    bool keyPressed(const KeyEvent&) override;
    bool wantsTextInput() const override { return searching_; }
    void focusLost() override { searching_ = false; repaint(); }
    void mouseDown(const MouseEvent&) override;
    void mouseDrag(const MouseEvent&) override;
    bool mouseWheel(const MouseEvent&) override;
    bool browserDrop(const BrowserDrag&, const MouseEvent&) override;
    void enqueue(const std::vector<std::string>& paths, int deck = -1);
    bool loading() const;

private:
    struct Job
    {
        std::unique_ptr<engine::DjTrack> result;
        std::atomic<bool> done{false};
    };
    struct Row
    {
        juce::File file;
        engine::DjFormat format;
        engine::DjAnalysis analysis;
        std::shared_ptr<Job> job;
        bool failed = false, played = false;
    };
    struct Found
    {
        juce::File file;
        engine::DjFormat format;
        int deck;
        bool folder;
    };
    struct Batch
    {
        std::mutex mutex;
        std::deque<Found> files;
        std::atomic<bool> cancel{false}, done{false};
    };
    std::vector<std::shared_ptr<Batch>> batches_;
    std::unordered_set<std::string> paths_;
    std::unique_ptr<juce::ThreadPool> discovery_;
    std::vector<Row> rows_;
    std::vector<int> order_, columns_[2];
    void rebuildOrder();
    void fromSet();
    bool collect();
    int loaded_[2]{-1, -1}, pending_[2]{-1, -1};
    std::shared_ptr<Job> loads_[2];
    std::unique_ptr<juce::ThreadPool> scans_, decoders_;
    std::unique_ptr<juce::FileChooser> picker_;
    void load(int index, int deck, bool suggestion = false);
    engine::DjAnalysis targetProfile(int lead) const;
    bool suggested_[2]{};
    int energy_ = 0;
    bool searching_ = false, overview_ = false, wasPlaying_ = false;
    float dragX_ = 0;
    double dragTime_ = 0;
    std::string query_;
    void pick(bool folder);
    int best(int lead) const;
    void clear();
    int scroll_[2]{}, drag_ = -1, sort_ = 0, sortedLead_ = -1;
    bool reverse_ = false;
    std::string notice_;
    Widget *buttons_[2][3]{}, *knobs_[2][8]{}, *auto_, *length_, *mix_, *fader_, *files_, *folder_, *energyButton_, *set_, *clear_;
    Rect wave_[2], deck_[2], queue_[2], header_[2], plan_, count_, search_, library_;
    std::array<Rect, 8> cells(Rect) const;
};
}
