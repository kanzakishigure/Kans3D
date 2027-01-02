#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <variant>
#include "Kans3D/RHI/RHI.h"
#include "Kans3D/UI/UIInstance.h"

namespace Kans
{
    class AssetChangeObserver;
    class RenderAssetCache;
    class Renderer;
    class GpuShader;
    struct GpuMaterialBindings;
    class UIRenderer;
    class ViewTarget;
    struct ViewUI;

    struct UIPreviewBackground
    {
        // Color and Grid values use display-space RGB, with linear alpha for Color.
        struct Transparent
        {
            bool operator==(const Transparent&) const { return true; }
        };
        struct Color
        {
            glm::vec4 Value {0, 0, 0, 1};
            bool      operator==(const Color& other) const { return Value == other.Value; }
        };
        struct Grid
        {
            glm::vec3 Light {0.32f};
            glm::vec3 Dark {0.22f};
            uint32_t  CellSize = 16;
            bool      operator==(const Grid& other) const
            {
                return Light == other.Light && Dark == other.Dark && CellSize == other.CellSize;
            }
        };
        struct Texture
        {
            // RGBA8Unorm inputs use the encoded display convention of ViewTarget.
            RenderHardware::Handle<RenderHardware::Texture> Image;
            // Increment when the caller renders new contents into the same texture.
            uint64_t Revision = 0;
            bool operator==(const Texture& other) const { return Image == other.Image && Revision == other.Revision; }
        };
        using Value = std::variant<Transparent, Color, Grid, Texture>;
    };

    struct UIPreviewOptions
    {
        glm::uvec2                     Size {256, 256};
        UIPreviewBackground::Value     Background;
        std::optional<UIStateOverride> StateOverride;
        // The designer can show a fixed pixel canvas at a different display resolution.
        std::optional<glm::uvec2>      LayoutSize;
        float                          Time = 0;
        bool                           operator==(const UIPreviewOptions& other) const
        {
            return Time == other.Time && Size == other.Size && LayoutSize == other.LayoutSize &&
                   Background == other.Background && StateOverride == other.StateOverride;
        }
    };

    struct UIPreviewResult
    {
        // sRGB-encoded, linear-premultiplied RGB and linear alpha in RGBA8Unorm storage.
        RenderHardware::Handle<RenderHardware::Texture> Texture;
        glm::uvec2                                      Size {};
        bool                                            Complete = false;
    };

    // Render-thread only. The renderer owns the preview target and may update its contents on the next Render.
    class UIPreviewRenderer
    {
    public:
        explicit KANS_API UIPreviewRenderer(std::shared_ptr<Renderer>, std::shared_ptr<RenderAssetCache> = {});
        KANS_API ~UIPreviewRenderer();
        KANS_API UIPreviewResult Render(const std::shared_ptr<UIInstance>&, const UIPreviewOptions& = {});
        UIPreviewResult RenderMaterial(const GpuShader&, const GpuMaterialBindings&, glm::uvec2 size, float time = 0);
        const UIInstance* Snapshot() const { return m_Snapshot.get(); }
        uint64_t        GetRenderCount() const { return m_RenderCount; }

    private:
        void Draw(const ViewUI&, const UIPreviewOptions&);
        void DrawBackground(RenderHardware::CommandList&, const UIPreviewOptions&);

        std::shared_ptr<Renderer>                        m_Renderer;
        std::shared_ptr<RenderAssetCache>                m_Assets;
        std::shared_ptr<AssetChangeObserver>             m_AssetChanges;
        std::unique_ptr<ViewTarget>                      m_Target;
        std::unique_ptr<UIRenderer>                      m_UI;
        RenderHardware::Handle<RenderHardware::Pipeline> m_GridPipeline, m_TexturePipeline;
        RenderHardware::Handle<RenderHardware::Sampler>  m_BackgroundSampler;

        std::weak_ptr<UIInstance>                                          m_Source;
        uint64_t                                                           m_SourceRevision = 0;
        std::shared_ptr<UIInstance>                                        m_Snapshot;
        std::optional<UIPreviewOptions>                                    m_LastOptions;
        std::set<AssetID>                                                  m_Dependencies;
        std::map<AssetID, RenderHardware::Handle<RenderHardware::Texture>> m_StreamedTextures;
        bool                                                               m_ResourcesComplete = false;
        bool                                                               m_ReadsTime         = false;
        bool                                                               m_PendingGlyphs     = false;
        uint64_t                                                           m_RenderCount       = 0;
    };
} // namespace Kans
