#pragma once
#include <cstdint>
#include <string>
namespace Kans
{
    struct CaptureControls
    {
        static inline std::string Group;
        static inline bool        Expand = false, Found = false, HideOverlays = false;
        static inline uint64_t    CameraID = 0;
        static inline unsigned    Width = 0, Height = 0;
    };
} // namespace Kans