#pragma once
#include "ui/views/ReferenceFace.h"

namespace sonora::ui
{
ReferenceFace* addMasteringFace(Widget&, devices::DeviceProcessor*, ReferenceFace::Tag, std::function<void()> open);
}
