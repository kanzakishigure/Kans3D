#pragma once
#include <map>
#include <unordered_map>
#include "Kans3D/Renderer/2D/PictureSamplers.h"
#include <set>
#include "Kans3D/Renderer/2D/GpuFontAtlas.h"
#include "Kans3D/Renderer/Graph/RenderGraph.h"
#include "Kans3D/Renderer/View/RenderView.h"
namespace Kans
{
    class Renderer;
    class GpuShader;
    struct GpuMaterialBindings;
    struct UIStateOverride;
    // Rectangular clips intersect in canvas space. Rotated panels use their canvas AABB,
    // not a rotated/stencil mask. Screen batches also use scissors; world batches clip in the fragment shader.
    class UIRenderer
    {
    public:
        static void ConfigurePipeline(RenderHardware::PipelineDesc& pipeline,
                                      bool                          screen,
                                      bool                          doubleSided,
                                      bool                          alwaysOnTop,
                                      bool                          material);

        explicit UIRenderer(Renderer& renderer) : m_Renderer(renderer) {}
        struct StaticPreview
        {
            const GpuShader*                                                   Shader   = nullptr;
            const GpuMaterialBindings*                                         Bindings = nullptr;
            const UIStateOverride*                                             Override = nullptr;
            std::set<AssetID>                                                  Dependencies;
            std::map<AssetID, RenderHardware::Handle<RenderHardware::Texture>> StreamedTextures;
            bool                                                               ReadsTime     = false;
            bool                                                               PendingGlyphs = false;
        };
        bool                                                         Prepare(std::vector<ViewUI>&,
                                                                             RenderAssetCache*,
                                                                             glm::uvec2     viewport,
                                                                             StaticPreview* preview = nullptr,
                                                                             float          time    = 0);
        static glm::mat4                                             ScreenProjection(glm::uvec2 viewport);
        void                                                         Draw(RenderHardware::CommandList&,
                                                                          const ViewUI&,
                                                                          const glm::mat4& deviceProjection,
                                                                          const RenderHardware::RenderingDesc&,
                                                                          glm::uvec2 viewport,
                                                                          size_t     first = 0,
                                                                          size_t     end   = size_t(-1));
        using Background = std::function<void(RenderGraphContext&, RenderHardware::RenderingDesc&)>;
        void                                                         AddScreenPasses(RenderGraph&,
                                                                                     const char*,
                                                                                     std::vector<GraphUse>,
                                                                                     glm::uvec2,
                                                                                     const ViewUI*,
                                                                                     size_t,
                                                                                     Background);
        std::vector<RenderHardware::Handle<RenderHardware::Texture>> Textures() const;
        struct Statistics
        {
            size_t Batches = 0, Quads = 0, Blurs = 0, Builds = 0, WidgetsBuilt = 0;
        };
        const Statistics& Stats() const { return m_Stats; }

        size_t SamplerCount() const { return m_Samplers.Count(); }

    private:
        PictureSamplers m_Samplers;
        struct Vertex
        {
            glm::vec2 Position, UV;
            glm::vec4 Color, UVBounds, Metrics, Outline, Shadow, Effects;
        };
        struct MaterialVertex
        {
            glm::vec4 LocalSize;
            float     Progress;
        };
        struct WidgetRange
        {
            size_t First, Count, TextureStart, TextureCount;
        };
        struct MaterialDraw
        {
            bool                                                         ReadsTime;
            std::vector<AssetID>                                         Textures;
            RenderHardware::Handle<RenderHardware::Shader>               Program;
            RenderHardware::Handle<RenderHardware::BindGroupLayout>      Engine, Material;
            RenderHardware::Handle<RenderHardware::BindGroup>            Group;
            std::vector<RenderHardware::Handle<RenderHardware::Texture>> Images;
            AssetID                                                      RuntimeMaterial;
            uint64_t                                                     Revision = 0;
            Ref<const InstanceMaterialParameters>                        Overrides;
        };
        struct Batch
        {
            RenderHardware::Handle<RenderHardware::Texture> Texture;
            RenderHardware::Handle<RenderHardware::Sampler> Sampler;
            glm::vec4                                       Clip;
            uint32_t                                        First = 0, Count = 0;
            std::shared_ptr<MaterialDraw>                   Draw;
        };
        struct Blur
        {
            size_t    Before;
            glm::mat4 Local;
            glm::vec4 Bounds, Radii, Shape, Clip;
        };
        struct Geometry
        {
            std::weak_ptr<UIInstance> Instance;
            uint64_t                                         PromptRevision = 0;
            std::vector<Vertex>                              CPUVertices;
            std::vector<MaterialVertex>                      CPUParameters;
            std::unordered_map<uint64_t, WidgetRange>        Ranges;
            std::vector<AssetID>                             Pictures;
            std::map<AssetID, std::shared_ptr<MaterialDraw>> Shared;
            RenderAssetCache*         Assets   = nullptr;
            uint64_t                  Revision = 0, AssetRevision = 0, SamplerRevision = 0;
            size_t                    Quads = 0, PriorBlurs = 0;
            glm::mat4                 Transform {1};
            glm::uvec2                Viewport {};
            bool                      Screen = false, Reusable = false;
            std::map<AssetID, RenderHardware::Handle<RenderHardware::Texture>> Textures;
            RenderHardware::Handle<RenderHardware::Buffer> Vertices;
            RenderHardware::Handle<RenderHardware::Buffer> MaterialVertices;
            std::vector<Blur>                              Blurs;
            std::vector<Batch>                             Batches;
        };
        bool Build(const ViewUI&, RenderAssetCache*, StaticPreview*, glm::uvec2 viewport);
        Renderer&                                                 m_Renderer;
        std::map<const UIInstance*, Geometry>                     m_Geometry;
        std::map<const FontAsset*, std::unique_ptr<GpuFontAtlas>> m_Atlases;
        RenderHardware::Handle<RenderHardware::Texture>           m_White;
        RenderHardware::Handle<RenderHardware::Sampler>           m_WhiteSampler;
        RenderHardware::Handle<RenderHardware::BindGroupLayout>   m_Layout;
        RenderHardware::Handle<RenderHardware::BindGroupLayout>   m_BlurLayout;
        std::set<AssetID>                                         m_WorldWarnings;
        bool                                                      m_LimitWarned = false;
        float                                                     m_Time = 0;
        std::set<AssetID>                                         m_Warned;
        Statistics                                                m_Stats;
    };
} // namespace Kans
