#include "plugin/SonoraMasterPluginEditor.h"

#include "plugin/SonoraMasterPlugin.h"
#include "ui/views/SonoraMasterFace.h"

namespace sonora::plugin
{
SonoraMasterPluginEditor::SonoraMasterPluginEditor(SonoraMasterPlugin& plugin) : ProFaceEditor(plugin)
{
    face_ = view().makeFace<ui::SonoraMasterFace>(plugin.device());
    open();
}
} // namespace sonora::plugin
