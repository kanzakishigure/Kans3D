#pragma once
#include "Kans3D/Core/Base/Api.h"
#ifdef _WIN32
#include "Kans3D/Project/SplashSettings.h"
#include "Kans3D/Renderer/Resource/Texture.h"

namespace Kans
{
    // Opaque, top-down Windows DIB pixels, prepared by the exporter.
    struct SplashPicture
    {
        glm::ivec2             Size {};
        std::vector<std::byte> Pixels;
    };

    struct WindowsSplash
    {
        SplashSettings        Settings;
        SplashPicture         Picture;
        std::string           Name;
        std::filesystem::path Icon;
        glm::ivec2            Size {};
        float                 Scale = 1;
        std::vector<uint32_t> Pixels;
        Ref<Texture2D>        Image;

        KANS_API void Render(glm::ivec2 size, float scale, float centreScale = 1);
        KANS_API void Paint(void* dc, float progress) const;
        KANS_API void Draw(glm::vec2 position, float progress, float opacity = 1, bool preview = false);
    };
} // namespace Kans
#endif
