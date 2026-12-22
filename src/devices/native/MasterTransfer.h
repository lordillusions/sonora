#pragma once
#include <algorithm>
#include <cmath>

namespace sonora::devices
{
inline float clipMagnitude(float a, float ceiling, float knee, bool saturate)
{
    if (knee > 0 && a > ceiling - knee)
    {
        const float x = a - (ceiling - knee);
        if (saturate) return ceiling - knee + knee * std::tanh(x / knee);
        if (x < 2 * knee) return a - x * x / (4 * knee);
    }
    return std::min(a, ceiling);
}
}
