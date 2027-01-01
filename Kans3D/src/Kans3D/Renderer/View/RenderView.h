#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <functional>
#include <optional>
#include <unordered_set>
#include <glm/glm.hpp>
#include <glm/gtc/packing.hpp>
#include "Kans3D/Core/TimeStep.h"
#include "Kans3D/Renderer/Camera/Camera.h"
#include "Kans3D/Renderer/Resource/RenderAssetCache.h"
#include "Kans3D/Scene/Components/Components.h"
#include "Kans3D/Scene/Environment/EnvironmentSettings.h"
#include "Kans3D/UI/UIInstance.h"
#include "Kans3D/Renderer/Drawing/GizmoDraw.h"
#include "Kans3D/Renderer/Graph/GraphCapture.h"
#include "Kans3D/Renderer/Passes/ImmediatePassState.h"
#include "Kans3D/Renderer/Lighting/Fog.h"
#include "Kans3D/Renderer/Geometry/MeshLodSettings.h"
#include "Kans3D/Renderer/Camera/Picture.h"
#include "Kans3D/Renderer/RenderSettings.h"
#include "Kans3D/Renderer/RenderStatistics.h"
#include "ViewSorting.h"

namespace Kans
{
    struct AreaLightResources;
    class Scene;
    class RenderFeatureSet;
    class RenderWorld;
    struct ShadowResources;
    namespace Vfx
    {
        struct EmitterInstance;
    }
    struct ParticlePickSample
    {
        const Vfx::EmitterInstance* Emitter;
        glm::vec3 Centre {0};
    };
    struct ScenePickHit
    {
        UUID                     EntityID = 0, InstanceRoot = 0;
        std::optional<glm::vec3> Position;
        std::optional<uint32_t>  MaterialSlot, Section;
        SortPart                 Part = SortPart::Entity;
    };
    struct SlotHighlight
    {
        UUID                    Entity = 0;
        std::optional<uint32_t> Slot; // nullopt matches the whole subtree.
        glm::vec4               Color {1, .62f, .15f, 1};
    };
    struct ViewHighlights
    {
        std::vector<UUID>                        Selected; // Primary first; includes mesh descendants.
        std::vector<SlotHighlight>               Highlights;
        // Draw only these (entity subtree, slot) parts; empty draws everything.
        std::vector<std::pair<UUID, uint32_t>> Isolate;
    };
    struct SceneRenderStats
    {
        uint32_t DrawCalls = 0;
        uint64_t Triangles = 0;
        uint32_t PrepassDrawCalls   = 0;
        uint32_t VelocityDrawCalls  = 0;
        uint64_t PrepassTriangles   = 0;
        ClusterStatistics Clusters;
        struct ShadowWork
        {
            ClusterStatistics Counts;
            uint32_t Dispatches = 0, Runs = 0;
            uint32_t Policy = 0, Cached = 0, Deferred = 0, Sparse = 0, LowRejection = 0, Unsupported = 0;
        } Cascades, Spots, PointFaces;
        uint64_t VisibleMeshlets = 0;
        std::array<uint64_t, MeshLodLimit> TrianglesByLod {};
        uint64_t SimulatedParticles = 0, ParticleDraws = 0;
        std::optional<float> AutoExposureEV;
    };
    struct ShadowStatistics
    {
        uint32_t Passes = 0, DrawCalls = 0, CastersCulled = 0;
        uint32_t                          ShadowedLights = 0, SkippedShadowLights = 0;
        uint32_t                          SpotMapsRequested = 0, SpotMapsAssigned = 0;
        uint64_t CachedCasters = 0, StaticCastersRendered = 0, MovableCastersRendered = 0, CacheBytes = 0;
        uint32_t CacheHits = 0, CacheMisses = 0;
        uint32_t                          SkinningDispatches = 0;
        uint64_t                          SkinningBytes      = 0;
        std::vector<ShadowPassStatistics> PerPass;
    };
    struct SpriteStatistics
    {
        uint32_t DrawCalls = 0, QuadCount = 0;
        uint32_t GetTotalVertexCount() const { return QuadCount * 4; }
        uint32_t GetTotalIndexCount() const { return QuadCount * 6; }
    };
    struct RenderCamera
    {
        Camera    camera;
        glm::mat4 viewMatrix;
        glm::vec3 Position;
        UUID      SourceEntity = 0;
    };
    using SceneRendererCamera = RenderCamera; // Editor facade compatibility.
    struct SceneInfo
    {
        PostProcessSettings     PostProcess;
        DirLight            dirLight;
        PointLight          pointLight;
        RenderCamera            sceneCamera;
        std::vector<PointLight> pointLights;
        std::vector<SpotLight>  spotLights;
        std::vector<AreaLight>  areaLights;
        bool                    HasDirectionalLight = false;
    };
    enum class ModelStencilMode
    {
        Disabled,
        WriteReference
    };
    enum class ModelGeometryMode
    {
        Default,
        StencilOutline,
        BackFaces
    };
    enum class SceneViewMode
    {
        Lit,
        BaseColor,
        Normals,
        Wireframe,
        ShadowCascades,
        RayTracedInstances,
        ReflectionProbeWeights, IndirectDiffuse, RayTracedShadowMask, PathTraced
    };
    struct PrefabPreview
    {
        AssetID   Prefab;
        glm::mat4 Transform {1};
    };
    struct ViewMeshSubmission
    {
        MeshComponent    Mesh;
        glm::mat4        Transform {1};
        UUID             EntityID = 0, InstanceRoot = 0;
        ModelStencilMode Stencil = ModelStencilMode::Disabled;
    };
    // A quad has only one local normal. Its instance normal matrix can carry
    // the colour, atlas region and repeat count alongside that transformed normal.
    // Rotate about the entity pivot so off-centre frames and sliced pieces stay together.
    inline glm::mat4 FaceSprite(const glm::mat4& pose, glm::vec3 toward, glm::vec3 up)
    {
        const auto right = glm::cross(up, toward);
        if (glm::dot(right, right) < 1e-12f)
            return pose;
        const auto axis    = glm::normalize(right);
        const auto forward = glm::normalize(glm::cross(axis, up));
        return {glm::vec4(axis * glm::length(glm::vec3(pose[0])), 0),
                glm::vec4(glm::normalize(up) * glm::length(glm::vec3(pose[1])), 0),
                glm::vec4(forward * glm::length(glm::vec3(pose[2])), 0),
                pose[3]};
    }

    struct ViewLight2D
    {
        UUID             Owner;
        glm::mat4        Transform;
        Light2DComponent Light;
    };
    struct ViewCaster2D
    {
        UUID                    Owner;
        glm::mat4               Transform;
        ShadowCaster2DComponent Caster;
        std::vector<std::pair<glm::vec2, glm::vec2>> ColliderEdges;
    };
    struct SpriteSurface
    {
        glm::vec4 Color, Rect;
        glm::vec2 Repeat;
        bool      Unlit;
        uint32_t  Piece;
        glm::mat4 EntityTransform {1};
        SpriteFacing                          Facing;
        glm::mat4                             SourceTransform {1};
        Ref<const InstanceMaterialParameters> Parameters;
        // Values starting at 64 select a reflected float vector in a custom Surface block.
        // Pack tint and value together to leave the pick and velocity words available.
        uint32_t  CustomWord = 0;
        glm::vec4 CustomValue {0};
        glm::vec3 DisplayCentre {0};
        SortPart  Part = SortPart::Sprite;
        uint32_t  PlaneSlot = 0;
        bool      Glow = false;
        bool      OrderedSurface = false;
        glm::mat4 InstanceData(glm::vec3 normal) const
        {
            glm::vec4 tint  = Color, emission(0);
            unsigned  flags = (Unlit ? 2 : 1) | (PlaneSlot << 6);
            if (Facing.FixedNormal && glm::dot(Facing.Normal, Facing.Normal) > 0)
                flags |= 32;
            if (Parameters && !CustomWord)
                for (const auto& value : *Parameters)
                {
                    if (!value.Resolved)
                        continue;
                    const auto& v = value.Value;
                    if (value.Parameter == "BaseColor")
                    {
                        flags |= 4;
                        tint = Color * glm::vec4(v[0], v[1], v[2], v[3]);
                    }
                    if (value.Parameter == "EmissiveColor")
                    {
                        flags |= 8;
                        emission.x = v[0];
                        emission.y = v[1];
                        emission.z = v[2];
                    }
                    if (value.Parameter == "EmissiveIntensity" && value.RuntimeOverride)
                    {
                        flags |= 16;
                        emission.w = v[0];
                    }
                }
            // Picking and motion reuse the two emission words. Neither needs radiance.
            const auto pack = [](float x, float y) { return glm::uintBitsToFloat(glm::packHalf2x16({x, y})); };
            if (CustomWord)
            {
                tint  = {pack(Color.r, Color.g),
                         pack(Color.b, Color.a),
                         pack(CustomValue.x, CustomValue.y),
                         pack(CustomValue.z, CustomValue.w)};
                flags = 63 + CustomWord;
            }
            return {tint,
                    Rect,
                    glm::vec4(normal, pack(emission.x, emission.y)),
                    glm::vec4(Repeat, pack(emission.z, emission.w), -float(flags))};
        }
        glm::mat4 Instance(const glm::mat4& transform) const
        {
            auto normal = glm::transpose(glm::inverse(glm::mat3(transform)))[2];
            if (Facing.FixedNormal && glm::dot(Facing.Normal, Facing.Normal) > 0)
            {
                const glm::mat3 axes(glm::normalize(glm::vec3(transform[0])),
                                     glm::normalize(glm::vec3(transform[1])),
                                     glm::normalize(glm::vec3(transform[2])));
                normal = axes * Facing.Normal;
            }
            return InstanceData(normal);
        }
    };
    struct ViewShaderDraw
    {
        MeshKey          Mesh;
        glm::mat4        Transform;
        AssetID          Material;
        SceneViewMode    ViewMode;
        ModelStencilMode Stencil;
        glm::vec3 BoundsCentre() const { return glm::vec3(Transform * glm::vec4(LocalBounds.Center(), 1)); }
        // Prepared asset metadata only: extraction never resolves or uploads resources.
        Bounds              LocalBounds;
        MaterialRenderState Render;
        bool                Ready = false;
        uint32_t            Section = 0;
        UUID                EntityID = 0, InstanceRoot = 0;
        Bounds              WorldBounds;
        bool                HasWorldBounds = false;
        bool                CastShadows = true, ReceiveShadows = true;
        Ref<const SkinningPose> SkinPose;
        Ref<const InstanceMaterialParameters> Parameters;
        bool                                  RenderCustomDepth = false;
        uint8_t                               CustomStencil     = 0;
        Mobility                              RenderMobility    = Mobility::Movable;
        uint32_t                              SectionCount      = 1;
        const GpuMesh*                        InstanceMesh      = nullptr;
        const GpuMaterialBindings*            InstanceBindings  = nullptr;
        const GpuShader*                      InstanceShader    = nullptr;
        uintptr_t                             InstanceProgram   = 0;
        bool Scatter = false;
        bool                                  InstanceOrdered   = true;
        bool                                  GpuCull           = false;
        uint64_t                              HistoryIdentity   = 0;
        float                                 CullScreenSize    = 0;
        uint8_t                               Lod               = 0;
        Ref<const SpriteSurface>              Sprite;
        std::optional<int>                    RibbonOrder;
        SortPart                              Part = SortPart::Mesh;
        bool                                  RibbonLit = true;
        glm::mat4                             NormalMatrix() const
        {
            return Sprite ? Sprite->Instance(Transform) : glm::transpose(glm::inverse(Transform));
        }
    };
    // One view submission per ribbon. CPU streams use Draw.Mesh. GPU streams are
    // built after simulation, using stable indices instead of pointers into the world.
    struct RibbonSubmission
    {
        ViewShaderDraw Draw {};
        struct ParticleSource
        {
            size_t Emitter, Renderer;
        };
        std::optional<ParticleSource> Particle;
        std::vector<AssetID>          Pictures;
    };
    struct ViewGeometryDraw
    {
        glm::mat4             Transform;
        std::string           ShaderName;
        ModelGeometryMode     Mode;
        MeshKey                 Mesh;
        std::optional<uint32_t> Section;
        UUID                    EntityID = 0;
        Ref<const SkinningPose> SkinPose;
    };
    struct ViewTextDraw
    {
        KANS_API glm::vec3               SortingPoint(const RenderCamera& camera) const;
        TextComponent                    Style;
        glm::mat4                        Transform {1};
        UUID                             EntityID = 0, InstanceRoot = 0;
        std::shared_ptr<TextLayoutCache> Layout;
        Bounds                           WorldBounds;
        int                              MaskInteraction = 0;
        uint32_t                         PlaneSlot = 0;
    };
    struct ViewReadyDraw
    {
        size_t              DrawIndex;
        MaterialRenderState Render;
        float               DistanceSquared;
        bool                Text = false, AlwaysOnTop = false, UI = false;
        int                 Order = 0;
    };
    struct SpriteLayout;
    struct ViewSprite
    {
        glm::mat4      Transform;
        Ref<Texture2D> Texture;
        glm::vec4      Color;
        float          TilingFactor = 1;
        glm::vec4      UVRect {0, 0, 1, 1};
        bool           FlipX = false, FlipY = false;
        int            SortingOrder = 0;
        AssetID        TextureAsset;
        UUID           EntityID = 0, InstanceRoot = 0;
        bool           Pending = false;
        SortPart                              Part       = SortPart::Sprite;
        UUID                                LayerOwner = 0;
        std::shared_ptr<const SpriteLayout> Layout;
        AssetID                             Material;
        bool                                CastShadows = true, ReceiveShadows = true;
        std::optional<glm::mat4>            EntityTransform;
        SpriteFacing                          Facing;
        Ref<const InstanceMaterialParameters> Parameters;
        std::optional<bool>                 PixelSnap;
        bool                                RenderCustomDepth = false;
        uint8_t                             CustomStencil     = 0;
        SpriteLighting                        Lighting          = SpriteLighting::Material;
        std::array<AssetID, 3>                Maps {};
        bool                                  Glow      = false;
        uint32_t                              PlaneSlot = 0;
        Ref<const struct SpriteDeformation>   Deformation;
        bool                                  HardPixels() const;
    };
    struct ViewSpriteMask
    {
        ViewSprite Sprite;
        float      Threshold = .5f;
        size_t     First = 0, Last = SIZE_MAX;
        bool       Applies(const ViewSorting& sorting, SortingSubject id) const
        {
            const auto& item = sorting.Get(id);
            return First <= item.Layer && item.Layer <= Last && item.Group == sorting.Get(Sprite.LayerOwner).Group;
        }
    };
    struct ViewUI
    {
        std::shared_ptr<UIInstance> Instance;
        glm::mat4                   Transform {1}; // Canvas pixels -> world; screen canvases use pixel projection.
        bool                        Screen = true, AlwaysOnTop = false, DoubleSided = true;
        int                         SortOrder = 0;
        UUID                        EntityID  = 0;
        Bounds                      WorldBounds;
        int                         StackRank = 0;
        int                         CameraRank = 0;
        std::shared_ptr<const ViewSorting> InputSorting;
        float                              InputDistance = 0;
        std::optional<glm::mat4>    InputProjection;
        std::optional<glm::vec3>    LayerColour;
        glm::uvec2                  CanvasSize {0};
        RenderHardware::Handle<RenderHardware::Texture> BlurBackground;
    };
    struct GridSettings
    {
        bool     Enabled    = true;
        float    CellSize   = 1.0f;
        bool FixedCells = false;
        uint32_t MajorEvery = 10;
        // Display-space RGB; alpha is line opacity (scene alpha is preserved).
        glm::vec4 MinorColor {.38f, .38f, .38f, .28f};
        glm::vec4 MajorColor {.55f, .55f, .55f, .42f};
        glm::vec4 XAxisColor {.85f, .16f, .16f, .75f};
        glm::vec4 YAxisColor {.18f, .75f, .25f, .75f};
        glm::vec4 ZAxisColor {.18f, .38f, .90f, .75f};
        float     LineWidth = 1.0f; // Pixels; axes are 1.5 times wider.
        // Plane radius at low camera heights; scales by max(1, height/(10*CellSize)).
        float FadeDistance = 100.0f;
    };
    struct ViewGrid
    {
        enum class Plane
        {
            XZ,
            XY,
            YZ
        };
        Plane     Surface = Plane::XZ;
        glm::vec3 Origin {0}; // Snap offset, also the intersection of the coloured axes.
    };
    struct ViewSkybox
    {
        RenderHardware::Handle<RenderHardware::Texture> Texture;
        ImmediatePassState                              State;
    };
    struct ViewSpriteBatch
    {
        RenderHardware::Handle<RenderHardware::CommandList> Commands;
        RenderHardware::Handle<RenderHardware::Texture>     Texture;
        // Recorded sprites opt into temporal rendering by retaining their unsubmitted projection upload.
        // SpriteBatch::SetBatchSubmissionSink supplies this metadata. Opaque legacy command lists cannot be
        // reprojected.
        RenderHardware::Handle<RenderHardware::Buffer> ProjectionBuffer;
        glm::mat4                                      Projection {1};
        // Recorded attachment handles/viewport cannot be resized. Keep immutable draw inputs
        // so the pipeline can record the same batch against a render-size target.
        std::function<RenderHardware::Handle<RenderHardware::CommandList>(const RenderHardware::RenderingDesc&,
                                                                          glm::uvec2)>
            RecordAtSize;
    };
    enum class ViewImmediateKind
    {
        Sprites,
        RecordedSprites,
        Skybox
    };
    struct ViewImmediate
    {
        ViewImmediateKind Kind;
        size_t            Index;
        size_t            Count = SIZE_MAX;
    };
    struct ViewEnvironment
    {
        RenderHardware::Handle<RenderHardware::Texture> IrradianceMap, RadianceMap;
        std::filesystem::path Source; // Resolved HDR path, when maps were precomputed by the caller.
        RenderHardware::Handle<RenderHardware::Texture> Skybox, ProbeSky;
    };
    // One view/frame. Owns intent, CPU sort metadata and resource handles, never borrowed meshes.
    // Matrices remain in the engine's coordinate convention until recording.
    struct ViewMaterialResources
    {
        std::shared_ptr<const GpuShader>           Shader;
        std::shared_ptr<const GpuMaterialBindings> Bindings;
    };
    struct PathTracerSettings
    {
        uint32_t MaxSamples = 1024, SamplesPerFrame = 1, MaxBounces = 8, Seed = 1, Restart = 0;
        float FireflyClamp = 0;
        uint32_t Environment = 1, Strategy = 0; // 0 MIS, 1 light only, 2 BSDF only
    };
    struct CameraPass
    {
        UUID            EntityID = 0;
        std::string     Name;
        CameraComponent Settings;
        glm::mat4       Transform {1};
        KANS_API glm::uvec4   Pixels(glm::uvec2 size) const;
        KANS_API RenderCamera CameraFor(glm::uvec2 size) const;
    };

    struct RenderView
    {
        PictureSettings                                Picture;
        bool                                           ConstrainPicture     = false;
        bool UnlitSprites = false;
        bool                                           SeparatePixelSprites = false;
        bool                               GameCameras = false, LightweightCapture = false, SkipPostEffects = false;
        std::shared_ptr<struct CameraWork> SharedCameraWork;
        std::optional<bool>                SaveParticleDepth;
        bool                               PreserveCameraDepth = false, LinearCapture = false, LinearResult = false;
        bool                               PostOnly = false, DeferScreen = false;
        std::optional<glm::vec4>           ClearColour;
        bool CapturingIrradiance = false;
        Ref<const TextureAsset> PreviousIrradiance;
        UUID CapturingProbe = 0;
        bool ForceNoCubeArrays = false;
        RenderHardware::Handle<RenderHardware::Buffer> ProbeList;
        RenderHardware::Handle<RenderHardware::Texture> ProbeAtlas;
        RenderHardware::Handle<RenderHardware::Buffer> VolumeList;
        std::array<RenderHardware::Handle<RenderHardware::Texture>, 8> VolumeTextures;
        PostProcessSettings GetPostProcessSettings() const
        {
            if (SkipPostEffects)
                return PostProcessSettings {};
            auto settings = Scene.sceneCamera.camera.ResolvePostProcess(Scene.PostProcess);
            if (ResolvedFocusDistance)
                settings.DepthOfField.FocusDistance = *ResolvedFocusDistance;
            if (Exposure)
                settings.Exposure = *Exposure;
            return settings.Validated();
        }
        std::optional<float>               ResolvedFocusDistance;
        SceneInfo                          Scene {};
        GraphCaptureSettings               Debug;
        CullingStatistics                  Culling;
        uint32_t                           BloomMipCount = 0;
        uint32_t                           BloomMipLimit = 10;
        ScalabilityTier                    Quality       = ScalabilityTier::High;
        DynamicResolutionSettings          DynamicResolution;
        float                              MeshLodBias           = 0;
        int                                ShadowLodBias         = 1;
        bool                               HalfResolutionEffects = false;
        KANS_API void                      ApplyScalability();
        RenderFeatureSet* Features = nullptr; // Borrowed for this call; owned by the viewport/configuration.
        std::shared_ptr<RenderAssetCache>                 Assets;
        std::map<MeshKey, std::shared_ptr<const GpuMesh>> MeshResources;
        std::map<AssetID, ViewMaterialResources>          MaterialResources;
        std::optional<EngineFrameUniforms>                LightingUniforms;
        bool                                              UseFlatLightListsForTesting = false;
        std::string                                       Pipeline = "Forward";
        std::optional<float>                              Exposure;
        RenderHardware::Handle<RenderHardware::Texture>   GPUExposure;
        std::optional<Kans::AntiAliasing>                 AntiAliasing; // nullopt inherits the camera.
        std::optional<UpscalingSettings>                  Upscaling;    // nullopt inherits the camera.
        bool                                              DepthPrepass           = true;
        // A small view defaults to the direct path. Explicit true enables capable devices at any size.
        std::optional<ClusterMode> ClusterCulling;
        uint32_t ClusterThreshold = 0, ClusterCapacity = 0;
        std::optional<bool>                               GpuCulling;
        bool                                              TemporalJitter = false, Velocity = false, CameraCut = false;
        enum class DebugBuffer
        {
            None,
            Velocity,
            NormalRoughness,
            AmbientOcclusion,
            BentNormals,
            Reflections,
            ReflectionHitMask, ReflectionSource
        } DebugBuffer                                                            = DebugBuffer::None;
        Kans::AntiAliasing                                EffectiveAA            = Kans::AntiAliasing::None;
        // Headless callers share this token across views; application rendering supplies its global frame number.
        std::optional<uint64_t>                           RenderTextureFrame;
        bool                                              UpdatePrefabs = true;
        bool                                              ReadOnlyParticles = false;
        std::shared_ptr<const MaterialParameterUniforms>  MaterialParameters;
        float                                             Time         = 0;
        TimeStep                                          FrameTimeDelta {1.f / 60.f};
        uint32_t                                          MaxShadowedPointLights = 4;
        uint32_t StaticPointFaceBudget = 6;
        uint32_t                                          MaxShadowedSpotLights  = 8;
        bool                                              HalfRateSpotShadows = false;
        uint32_t                                          SpotShadowAtlasSize = 2048; // Pixels per side, at most 4096.
        bool                                              CacheStaticShadows     = true;
        bool                                              BatchStaticMeshes      = true;
        bool                                              CacheDrawPreparation   = true;
        std::shared_ptr<ShadowResources>                  Shadows;
        std::vector<ViewFogVolume>                        FogVolumes;
        std::vector<FieldRecord>                          FogWind;
        FogDensityInjector                                InjectFogDensity;
        bool                                              BeamHalfResolution = true;
        std::shared_ptr<AreaLightResources>               AreaLighting;
        // Per-view runtime source override by entity UUID; accepts sampled 2D render targets with mips.
        std::unordered_map<UUID, RenderHardware::Handle<RenderHardware::Texture>> AreaLightSources;
        ShadowStatistics                                  ShadowStats;
        uint32_t ShadowMaskSlice = 0;
        RayTracedShadowStatistics RayTracedShadows;
        bool                                              ExtractWorld = true;
        // With ExtractWorld: the scene's screen and world UI join the view (off: the view leaves them out).
        bool                                              ExtractWorldUI = true;
        glm::vec4                                         Fade {0}; // sRGB colour and linear opacity
        EnvironmentSettings Environment; // Effective settings; independent when UseWorldEnvironment is false.
        std::optional<std::filesystem::path> EnvironmentPath; // nullopt inherits world; empty disables IBL.
        bool                                 DrawEnvironment     = true;
        bool                                 UseWorldEnvironment = true;
        bool                                 UseVolumes = true;
        glm::uvec2                         Viewport {0};
        PathTracerSettings PathTracer;
        SceneViewMode                      DebugMode = SceneViewMode::Lit;
        std::unordered_set<AssetID>          UnresolvedMeshes;
        std::vector<ViewMeshSubmission>    Meshes;
        ViewHighlights                       Highlights;
        // Opt-in view intent; never stored in Scene or its persistent render records.
        std::unordered_set<UUID> HiddenEntities;
        uint32_t                                RenderLayers         = UINT32_MAX;
        ViewSorting                             Sorting;
        std::vector<ViewSpriteMask>             SpriteMasks;
        std::vector<ViewLight2D>                Lights2D;
        std::vector<ViewCaster2D>               Casters2D;
        Ref<const std::vector<int32_t>>         PlaneData;
        bool HasPlaneGlow = false;
        struct ParticleReceiver
        {
            SpriteLighting Lighting;
            uint32_t Slot = 0;
        };
        std::unordered_map<uint64_t, ParticleReceiver> ParticleReceivers;
        bool                                    SortingColours = false;
        ParticlePickSample* ParticlePick = nullptr;
        // Competing pictures share one pass without changing alpha testing or depth writes.
        bool InSortedPass(const ViewReadyDraw& item) const
        {
            if (item.Text || item.UI || IsTransparentMaterial(item.Render.AlphaMode))
                return true;
            const auto& sprite = Draws[item.DrawIndex].Sprite;
            return sprite && (HasPlaneGlow || sprite->OrderedSurface);
        }
        SortingSubject SortingOwner(const ViewReadyDraw& item) const
        {
            if (item.Text)
                return {Texts[item.DrawIndex].EntityID, SortPart::Text};
            if (item.UI)
                return {UIs[item.DrawIndex].EntityID, SortPart::UI};
            const auto& draw = Draws[item.DrawIndex];
            return {draw.EntityID, draw.Sprite ? draw.Sprite->Part : draw.Part};
        }
        bool                                    OverrideCameraLayers = false;
        bool                                    LayerColours = false, LayerLights = false;
        std::optional<std::unordered_set<UUID>> ShowOnly;
        // Whole objects still use ShowOnly. Only mixed-layer objects need per-part exclusions.
        using PartMask = std::unordered_map<UUID, uint32_t>;
        Ref<const PartMask> HiddenParts;
        bool HidesPart(UUID id, SortPart part) const
        {
            if (!HiddenParts)
                return false;
            auto found = HiddenParts->find(id);
            return found != HiddenParts->end() && (found->second & (1u << unsigned(part)));
        }
        std::unordered_set<UUID>                ShadowOnly;
        // Flattened once per extraction, also used by shadows, VFX and selection overlays.
        std::unordered_set<UUID>             HiddenHierarchy;
        std::vector<ViewShaderDraw>        Draws;
        std::vector<RibbonSubmission>        Ribbons;
        std::vector<ViewTextDraw>            Texts;
        std::vector<ViewUI>                  UIs;
        std::vector<ViewReadyDraw>         MaterialOrder;
        std::vector<size_t>                Opaque, Mask, Blend; // Draw indices, in their filtered execution order.
        std::vector<ViewGeometryDraw>      Geometry;
        std::vector<ViewSprite>            Sprites;
        GridSettings                         Grid;
        std::vector<ViewGrid>              Grids;
        std::vector<ViewSkybox>            Skyboxes;
        std::vector<ViewSpriteBatch>       SpriteBatches; // Pre-recorded immediate sprite batches.
        std::vector<ViewImmediate>         ImmediateOrder;
        ViewEnvironment                    EnvironmentMaps;
        RenderHardware::Handle<RenderHardware::Texture> BrdfLUT;
        std::optional<PrefabPreview>                    Preview;
        // Editor transform handles, drawn last over the display image (TransformGizmo feature).
        std::vector<GizmoDraw> Gizmo;
        // File output cannot use temporary ray hit groups.
        bool RequireRayMaterials = false;
    };
    // Scene-camera game view: no editor features, highlights or previews.
    KANS_API void ApplyProjectSpotShadows(RenderView& view);
    KANS_API std::optional<RenderView> MakeRuntimeView(Scene& scene, glm::uvec2 viewport);
    // CPU-only extraction of an available mesh; absent data emits no draws.
    void
    ExtractMeshDraws(RenderView& view, const ViewMeshSubmission& submission, SceneViewMode mode, const GpuMesh* mesh);
    // Planes extracted from a device view-projection matrix (Vulkan depth 0..1).
    class Frustum
    {
    public:
        bool IntersectsSpot(const SpotLight& light) const;
        explicit Frustum(const glm::mat4& deviceViewProjection);
        bool Intersects(const Bounds& worldBounds) const;

    private:
        std::array<glm::vec4, 6> m_Planes;
    };
    void ExtractDrawLists(RenderView& view, const Frustum* frustum = nullptr);
    // CPU-only packing shared by rendering and analytic contract tests.
    EngineFrameUniforms MakeLightingUniforms(const SceneInfo& scene);
} // namespace Kans
