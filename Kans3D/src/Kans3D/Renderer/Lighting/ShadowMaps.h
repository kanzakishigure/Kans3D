#pragma once
#include "Kans3D/Renderer/View/RenderViewInternal.h"

namespace Kans
{
    class RenderGraph;
    struct RenderFrame;
    struct StaticShadowKey
    {
        uint64_t       World = 0, Casters = 0;
        glm::mat4      Matrix {1};
        glm::vec4      Position {0};
        ShadowSettings Settings;
        float          Split = 0;
        glm::dvec3     TexelCenter {0}; // XY texel indices and Z depth-step index.
        glm::vec3 LightPosition {0}, LightDirection {0}, LightUp {0};
        uint64_t  Light = 0;
        bool           operator==(const StaticShadowKey& b) const;
    };
    struct StaticShadowCache
    {
        RenderHardware::Handle<RenderHardware::Texture> Depth;
        StaticShadowKey                                 Key;
        uint64_t                                        Casters = 0, CasterCullFrame = 0;
        bool                                            Valid   = false, Empty = false;
        bool                                            Spot         = false;
        uint64_t                                        LastSelected = 0;
        std::string                                     CullName;
        uint32_t                                        Face = 0;
#ifndef KS_DIST
        bool                  HasKey = false;
        ShadowCacheMissReason MissReason(const StaticShadowKey& key, bool directional) const;
#endif
        bool Matches(const StaticShadowKey& key) const { return Valid && Key == key; }
    };
    struct StaticShadowImage
    {
        RenderHardware::Handle<RenderHardware::Texture> Live, Depth;
    };
    struct SpotShadowTile
    {
        uint32_t Light = 0, X = 0, Y = 0, Resolution = 0;
        uint64_t Entity = 0;
        bool     operator==(const SpotShadowTile& b) const
        {
            return Light == b.Light && X == b.X && Y == b.Y && Resolution == b.Resolution && Entity == b.Entity;
        }
    };
    struct SpotShadowSelection
    {
        uint32_t                    AtlasSize = 0;
        std::vector<SpotShadowTile> Tiles;
    };
    std::vector<SpotShadowTile> AllocateSpotShadows(const SceneInfo&,
                                                    uint32_t             size    = 2048,
                                                    uint32_t             cap     = 8,
                                                    SpotShadowSelection* history = nullptr,
                                                    const Frustum* frustum = nullptr);
    using ShadowLightId = std::pair<uint64_t, uint32_t>;
    struct ShadowLightMotion
    {
        glm::vec3 Position, Direction, Up;
        uint32_t  StillFrames;
    };
    struct ShadowDrawCache;
    struct ShadowResources
    {
        struct SpotDepth
        {
            glm::mat4 Projection {0};
            glm::vec2 Bias {0};
        };
        std::array<SpotDepth, EngineSpotLightLimit> SpotDepths {};
        RenderHardware::Handle<RenderHardware::Texture>                         Directional;
        std::array<RenderHardware::Handle<RenderHardware::Texture>, 4>          Points;
        RenderHardware::Handle<RenderHardware::Sampler>                         Compare, Raw, CookieSampler;
        RenderHardware::Handle<RenderHardware::Texture>                         Spots, Cookies;
        std::map<std::string, RenderHardware::Handle<RenderHardware::Pipeline>> DepthPipelines;
        std::array<std::weak_ptr<RenderHardware::Texture>, 24> ClearFaces;
        std::map<std::string, StaticShadowCache>                                StaticCaches;
        std::map<const RenderHardware::Texture*, StaticShadowImage>             StaticImages;
        SpotShadowSelection                                                     SpotSelection;
        std::vector<uint64_t> PointSelection;
        std::map<ShadowLightId, ShadowLightMotion>                              PointMotion, SpotMotion;
        uint64_t                                                                World = 0, Frame = 0;
        std::string                                                             StaticCasterKey;
        std::vector<uint8_t>                                                    StaticCasterLods;
        std::vector<std::shared_ptr<const void>>                                StaticCasterResources;
        uint64_t                                                                StaticRevision = 0;
        struct FaceFeedback
        {
            StaticShadowKey Key;
            std::shared_ptr<uint32_t> LowSamples;
        };
        // Separate direct, static and movable submissions for each light and cube face.
        std::map<std::tuple<ShadowLightId, uint32_t, unsigned>, FaceFeedback> Feedback;
        std::shared_ptr<struct ShadowClusterStorage>                           Clusters;
        std::shared_ptr<ShadowDrawCache>                                        DrawPreparation;
        void                                                                    InvalidateStaticCaches()
        {
            for (auto& item : StaticCaches)
                item.second.Valid = false;
        }
        uint64_t StaticCacheBytes() const
        {
            uint64_t bytes = 0;
            for (const auto& item : StaticImages)
                if (item.second.Depth)
                {
                    const auto& d = item.second.Depth->GetDesc();
                    bytes += uint64_t(d.Width) * d.Height * 4 *
                             (d.Dimension == RenderHardware::TextureDimension::Cube ? 6 : 1);
                }
            for (const auto& [name, cache] : StaticCaches)
                if (cache.Spot)
                    bytes += uint64_t(cache.Key.Settings.Resolution) * cache.Key.Settings.Resolution * 4;
            return bytes;
        }
    };
    struct ShadowCascade
    {
        glm::mat4 ViewProjection {1};
        glm::dvec3 TexelCenter {0}; // XY texel indices and Z depth-step index.
        float     Split = 0, BlendStart = 0, Radius = 0, TexelSize = 0, DepthRange = 0;
    };
    std::array<float, 4> ShadowSplits(float nearPlane, float farPlane, uint32_t count, float lambda);
    std::array<ShadowCascade, 4>
                          BuildShadowCascades(const RenderCamera& camera, glm::vec3 direction, ShadowSettings settings);
    std::vector<uint32_t> SelectPointShadows(const SceneInfo& scene, uint32_t cap = 4,
                                             const std::vector<uint64_t>& previous = {});
    glm::mat4                   SpotViewProjection(const SpotLight& light);
    // Initialized all-lit descriptors; no render pass is needed for the immutable fallback.
    std::shared_ptr<ShadowResources> CreateShadowFallback(RenderHardware::Device& device);
    // Custom depth draws main geometry only, using the first enabled DepthOnly pass,
    // otherwise ShadowCaster, otherwise built-in Standard depth. No main-depth occlusion.
    GraphTexture                     BuildCustomDepthPass(RenderGraph& graph, RenderFrame& frame, bool layers = false);
    KANS_API void BuildOverlayDepth(RenderGraph& graph, RenderFrame& display);
    void                             BuildShadowPasses(RenderGraph& graph, RenderFrame& frame);
} // namespace Kans
