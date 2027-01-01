#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <atomic>
#include <functional>
namespace Kans::RenderHardware
{
    class ImGuiRenderer;
}

namespace Kans
{
    // Installed only by a scripted editor process. The caller drives frame count and time.
    struct OffscreenSession
    {
        using Pump = std::function<void(float)>;
        std::function<void(Pump)>       Run;
        RenderHardware::ImGuiRenderer*  UI    = nullptr;
        unsigned                        Width = 1280, Height = 720;
        std::atomic<unsigned>           Compiling {0};
        float                           Time    = 0;
        float                           Delta   = 1.f / 60;
        static KANS_API OffscreenSession* Current;
    };
} // namespace Kans