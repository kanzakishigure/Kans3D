#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <functional>
#include <optional>
#include <set>
#include "Kans3D/Renderer/Shading/Pipeline/PipelineLibrary.h"

namespace Kans
{
    namespace Vfx
    {
        struct CompiledEmitter;
    }
    struct ExportPlan;
    class IAssetProvider;

    class ShaderCook
    {
    public:
        explicit ShaderCook(const ShaderLibrary* previous = nullptr) : m_Previous(previous) {}
        ShaderLibrary            Library;
        PipelineLibrary          Pipelines;
        std::set<std::pair<float, float>> ShadowBiases;
        size_t                   Reused = 0;
        bool                              SortedSprites = false, SpriteMasks = false;
        bool                     MaskedText = false, OverlayMasks = false;
        // An external render pass can use SpriteBatch without a sprite entity.
        bool PluginSprites = false;
        std::function<void()>    Checkpoint;
        std::vector<std::string> Warnings;

        std::function<bool()> Cancel;
        KANS_API void         Game(const ExportPlan& plan, const IAssetProvider& provider);
        bool UsesSamples(uint32_t count) const { return !GameOnly || (Samples & count) || (count > 1 && Samples > 1); }
        bool UsesTemporal() const { return !GameOnly || Temporal; }
        bool UsesSharpSprites() const { return !GameOnly || SharpSprites; }
        void Builtins();
        void Products(const ExportPlan& plan, const IAssetProvider& provider);
        void Material(ShaderData shader, bool standard = false, bool smoke = false);
        void Graphics(const std::string& name,
                      const std::string& vertex,
                      const std::string& fragment,
                      bool               skin      = false,
                      bool               particles = false,
                      bool               bindless  = false);
        void                  Compute(const std::string&                        name,
                                      const std::string&                        source,
                                      const std::map<std::string, std::string>& includes = {},
                                      bool                                      fsr      = false);
        void Ray(ShaderProductStage stage, const std::string& source, const std::string& name);

    private:
        void     ParticleKernels(const Vfx::CompiledEmitter& emitter);
        uint32_t Samples      = 1;
        bool     SharpSprites = false, PaddedPicture = false;
        bool     Post         = false;
        bool     Bloom = false, Dof = false, Reflections = false, AutomaticExposure = false;
        std::set<uint8_t> Stencils;
        std::map<AssetID, std::set<std::vector<std::string>>> DisabledPasses;
        bool     SecondUV = false, ShadowLights = false;
        bool     Probes       = false;
        bool     SingleSample = false, TraceShadows = false, TraceAO = false, TraceReflections = false;
        bool     TraceGI = false, CaptureProbes = false, Video = false, VfxSystem = false;
        bool     PlaneText = false;
        bool     Text = false, Sprites = false, Spot = false, Scatter = false, Occlusion = false;
        bool     ParticleVolume = false, MeshShadow = false, RibbonShadow = false;
        bool     ParticleMesh = false, ParticleSprite = false, ParticleRibbon = false;
        bool     GameOnly = false, Mesh = false, Effects = false, Skin = false, Instances = false;
        bool     StageStandard = false;
        bool     MaskedParticles = false;
        bool     Fog = false, Temporal = false, Canvas = false, CameraCoverage = false;
        std::map<AssetID, std::vector<MaterialRenderState>> Materials;
        std::map<AssetID, std::vector<MaterialRenderState>> SpriteStates;
        struct SurfaceState
        {
            MaterialRenderState      Render;
            std::vector<std::string> DisabledPasses;
        };
        std::map<AssetID, std::vector<SurfaceState>> MaskedStates;
        std::map<AssetID, std::set<RenderHardware::Format>> TextureTargets;
        AssetID                                            CurrentShader;
        std::vector<MaterialRenderState>                    States;
        const ShaderLibrary* m_Previous;
        using RayLayoutKey = std::pair<uint32_t, bool>;
        std::multimap<RayLayoutKey, PipelineRecipe> m_RayLayouts;
        void                                        Hits(const std::shared_ptr<const ShaderData>& material);
        const ShaderProgramCode& Build(const std::string& key, const std::function<ShaderProgramCode()>& generate);
        void                     Surface(PipelineRecipe    recipe,
                                         ShaderOutputSpace space,
                                         const ShaderPass* extra,
                                         bool              scatter,
                                         bool              particle);
        void                     Geometry(const ShaderData& shader, bool skin, bool particles, bool volume, bool depth);
    };
} // namespace Kans
