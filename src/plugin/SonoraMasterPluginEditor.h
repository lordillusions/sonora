#pragma once
// The Sonora Master VST3's window (MAS-10): the SonoraMasterFace's full layout (ProFaceEditor).

#include "plugin/ProFaceEditor.h"

namespace sonora::ui { class SonoraMasterFace; }

namespace sonora::plugin
{
class SonoraMasterPlugin;

class SonoraMasterPluginEditor final : public ProFaceEditor
{
public:
    explicit SonoraMasterPluginEditor(SonoraMasterPlugin&);
    ui::SonoraMasterFace& face() { return *face_; }

private:
    ui::SonoraMasterFace* face_ = nullptr;
};
} // namespace sonora::plugin
