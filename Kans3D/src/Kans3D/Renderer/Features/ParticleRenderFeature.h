#pragma once
#include <set>
#include "Kans3D/Asset/Runtime/MaterialShaderInterface.h"
#include "Kans3D/Renderer/Features/RenderFeature.h"
namespace Kans
{
    struct Bounds;
    class RenderAssetCache;
    class VfxSystemAsset;

    class ParticleRenderFeature final : public RenderFeature
    {
    public:
        void        Prepare(RenderView&, RenderFrame&) override;
        static bool PrewarmMaterials(RenderAssetCache&,
                                     const VfxSystemAsset&,
                                     bool                      fog,
                                     bool                      temporal,
                                     const std::set<uint32_t>& samples,
                                     std::set<AssetID>&        shaders);
        static std::vector<Bounds> ShadowReceivers(RenderFrame&);
        static void Simulate(RenderGraph&, RenderFrame&);
        static void RecordMeshShadows(RenderGraph&,
                                      RenderFrame&,
                                      RenderHardware::CommandList&,
                                      const EngineFrameUniforms&,
                                      const ShaderData&,
                                      std::vector<GraphUse>&,
                                      bool  point,
                                      float constantBias,
                                      float slopeBias);
        bool        RunsAt(RenderExtensionPoint p) const override
        {
            return p == RenderExtensionPoint::BeforeOpaque || p == RenderExtensionPoint::AfterTransparent;
        }
        std::function<void(size_t, size_t)> DrawMaterials;
        void AddPasses(RenderExtensionPoint, const RenderFeatureContext&) override;

    private:
        RenderHardware::Handle<RenderHardware::Texture> m_EmptyDepth;
    };
} // namespace Kans
