#include "kspch.h"
#include "UICursor.h"
#include <GLFW/glfw3.h>

namespace Kans
{
    bool ValidCursor(const TextureData& data, glm::vec2 hotspot)
    {
        return !data.RenderTexture && data.Kind == TextureKind::Texture2D && data.Format == TexturePixelFormat::RGBA8 &&
               data.AlphaMode != TextureAlphaMode::Premultiplied && data.Width && data.Width <= 128 && data.Height &&
               data.Height <= 128 && !data.Mips.empty() &&
               data.Mips.front().Pixels.size() == data.Width * data.Height * 4 && hotspot.x >= 0 && hotspot.y >= 0 &&
               hotspot.x < data.Width && hotspot.y < data.Height && glm::floor(hotspot) == hotspot;
    }

    UICursors::Handle UICursors::Create(unsigned width, unsigned height, unsigned char* pixels, glm::ivec2 hotspot)
    {
        GLFWimage image {int(width), int(height), pixels};
        return Handle(glfwCreateCursor(&image, hotspot.x, hotspot.y), glfwDestroyCursor);
    }

    void UICursors::Apply(void* window, void* cursor)
    {
        auto native = static_cast<GLFWwindow*>(window);
        if (glfwGetInputMode(native, GLFW_CURSOR) == GLFW_CURSOR_NORMAL)
            glfwSetCursor(native, static_cast<GLFWcursor*>(cursor));
    }

    void UICursors::Show(void* window, AssetID id, Ref<const TextureAsset> picture, glm::vec2 hotspot)
    {
        if (!id.IsValid())
            return Apply(window, nullptr);
        auto [it, inserted] = m_Entries.try_emplace(std::make_tuple(id, hotspot.x, hotspot.y));
        auto& entry         = it->second;
        if (inserted || entry.Source.lock() != picture || (!picture && entry.Cursor))
        {
            entry = {picture, {}};
            if (picture && ValidCursor(picture->GetData(), hotspot))
            {
                const auto&                data   = picture->GetData();
                const auto&                pixels = data.Mips.front().Pixels;
                const size_t               stride = 4 * data.Width;
                std::vector<unsigned char> rows(pixels.size());
                for (unsigned y = 0; y < data.Height; ++y)
                {
                    auto source = data.Origin == TextureOrigin::BottomLeft ? data.Height - 1 - y : y;
                    std::memcpy(rows.data() + y * stride, pixels.data() + source * stride, stride);
                }
                entry.Cursor = Create(data.Width, data.Height, rows.data(), glm::ivec2(hotspot));
            }
            if (!entry.Cursor && Log::GetCoreLogger())
                CORE_WARN("Cannot use cursor {}. Choose an uncompressed RGBA8 picture up to 128 x 128 with the hotspot "
                          "inside it.",
                          id.ToString());
        }
        Apply(window, entry.Cursor.get());
    }
} // namespace Kans
