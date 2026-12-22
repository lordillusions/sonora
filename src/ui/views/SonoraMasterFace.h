#pragma once
// Face of Sonora Master (MAS-10), on the ProFace kit: the device chain (compact), its own window and the VST3 editor (full).
//
// Full layout: the wordmark; nine module tabs in processing order, each with its switch under it; a display for the chosen
// module (the equaliser's curve, the dynamics' transfer curve, the gain the stabilizer or clarity applies now, the
// maximizer's reduction over the last seconds); the reduction meters and the latency; the module's controls as knobs and
// switches (the equaliser and the dynamics a band at a time).
//
// Compact layout: the nine module switches, the maximizer's main knobs, the reduction meters and the window button.
//
// Sonora's own face (no reference device in the app this file format comes from), so AGENTS rule 7 does not apply.

#include "devices/native/SonoraMaster.h"
#include "devices/native/SonoraMasterPresets.h"
#include "ui/MasterAssistJob.h"
#include "dsp/DeviceSpectrum.h"
#include "ui/views/ProFace.h"

#include <array>
#include <string>
#include <vector>

namespace sonora::ui
{
class SonoraMasterFace final : public ProFace
{
public:
    using M = devices::SonoraMaster;
    static constexpr SkColor kAccent = 0xFF4FD1C5, kReduce = 0xFFFFC14D;
    static constexpr Size kFull{1180, 700}, kCompact{900, 170};
    static constexpr int kPerPage = 24, kHistory = 240;

    explicit SonoraMasterFace(devices::SonoraMaster& device);
    int module() const { return module_; }
    int page() const { return page_; }
    int pages() const;
    void choose(int module, int page = 0);
    void mouseUp(const MouseEvent&) override;
    // The parameters shown for the chosen module and page (the module's switch excluded).
    std::vector<int> shownParameters() const;
    // MAS-11: tempo for tempo-synced preset times (the app's transport; unset in the VST3 = 120), and the last preset.
    std::function<double()> projectTempo;
    const std::string& presetStatus() const { return presetStatus_; }
    void presetApplied(const devices::MasterPresetResult&);
    MasterAssistJob& assistant() { return *assist_; }
    // The modules as they are processed now (MAS-10h).
    std::vector<int> chainOrder() const;
    void moveModule(int module, int by);

protected:
    void build(Layout) override;
    void paintBack(SkCanvas&, Layout) override;
    void paintFront(SkCanvas&, Layout) override;
    std::string idleHelp() const override;
    bool animate() override;

private:
    void paintControl(SkCanvas&, const Control&, int index) override;
    void paintDisplay(SkCanvas&, const Rect&);
    void paintMeters(SkCanvas&, const Rect&, bool labels);

    devices::SonoraMaster& master_;
    int module_ = M::Max, page_ = 0;
    std::array<float, kHistory> history_{};
    dsp::DeviceSpectrum spectrum_;
    int historyAt_ = 0, dragBand_ = -1;
    bool showSpectrum_ = false;
    std::array<float, kHistory> peaks_{};
    void moveBand(const MouseEvent&);
    float dynamics_ = 0, maximizer_ = 0;
    std::string presetStatus_, presetNotes_;
    std::shared_ptr<MasterAssistJob> assist_;
    bool builtActive_ = false, builtReady_ = false;
    int builtMode_ = -1;
    void paintStatus(SkCanvas&, Rect);
    int builtOrder_[M::moduleCount]{};
};
} // namespace sonora::ui
