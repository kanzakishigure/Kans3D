#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <atomic>
#include <map>
#include <unordered_set>
#include <entt.hpp>
#include "Kans3D/Renderer/Drawing/DebugDraw.h"
#include "RenderViewInternal.h"

namespace Kans
{
    class Entity;

    struct MeshSubmissionKey
    {
        uint64_t Submission = 0;
        UUID     Root = 0;
        size_t   Part = SIZE_MAX;
        UUID     EntityID = 0;

        static MeshSubmissionKey From(Entity entity, Entity root);
        bool operator<(const MeshSubmissionKey& other) const;
    };

    namespace Vfx
    {
        class VfxWorld;
    }
    class RayTracingScene;
    struct RayMaterialPrewarm;
    struct OcclusionMap;
    // Persistent scene data. Device-specific ray tracing state is leased only on demand.
    class RenderWorld
    {
    public:
        std::shared_ptr<RayTracingScene> RayTracing, ReferenceScene;
        std::shared_ptr<RayMaterialPrewarm> RayMaterials;
        struct DrawProxy
        {
            MeshKey   Mesh;
            AssetID   Material;
            uint32_t  Section = 0;
            glm::mat4 Transform {1};
            Bounds    LocalBounds, WorldBounds;
            UUID      EntityID = 0, InstanceRoot = 0;
            bool      CastShadows = true, ReceiveShadows = true;
            Ref<const SkinningPose> SkinPose;
            Ref<const InstanceMaterialParameters> Parameters;
            bool                                  RenderCustomDepth = false;
            uint8_t                               CustomStencil     = 0;
            Mobility                              RenderMobility    = Mobility::Movable;
            uint32_t                              SectionCount      = 1;
            float                                 CullScreenSize    = 0;
            Ref<const SpriteSurface>              Sprite;
        };
        struct Stats
        {
            size_t Created = 0, Updated = 0, Removed = 0;
            size_t EntitiesVisited = 0, PrefabsVisited = 0, PrefabNodesVisited = 0, BoundsUpdated = 0,
                   SpriteOrderVisits = 0;
        };
        struct Probe
        {
            UUID Id;
            ReflectionProbeComponent Settings;
            glm::mat4 Transform;
        };
        KANS_API std::vector<Probe> CollectProbes() const;
        struct Volume
        {
            UUID Id;
            IrradianceVolumeComponent Settings;
            glm::mat4 Transform;
        };
        KANS_API std::vector<Volume>              CollectVolumes() const;
        std::shared_ptr<struct DynamicGIStorage> DynamicGI;
        std::shared_ptr<struct IrradianceStorage> Irradiance;
        std::unordered_set<UUID> ProbeRefreshRequests;
        void RefreshReflectionProbe(UUID id) { ProbeRefreshRequests.insert(id); }
        std::shared_ptr<struct ProbeStorage> Probes;
        explicit RenderWorld(Scene& scene) : m_Scene(&scene) {}
        uint64_t GetIdentity() const { return m_Identity; }

    private:
        static void                         RefreshSpotTransform(SpotLight&, const glm::mat4&);
        static void                         RefreshAreaTransform(AreaLight&, const glm::mat4&);
        static KANS_API std::atomic<uint64_t> s_Identity;
        uint64_t                            m_Identity = s_Identity.fetch_add(1);

    public:
        RenderWorld() = default; // Dedicated procedural worlds (e.g. material preview).
        void SetProceduralDraws(std::vector<DrawProxy> draws) { m_ProceduralDraws = std::move(draws); }
        void SetProceduralLights(std::vector<PointLight> points,
                                 std::optional<DirLight> directional = {},
                                 std::vector<SpotLight>  spots       = {},
                                 std::vector<AreaLight>  areas       = {})
        {
            m_ProceduralPointLights = std::move(points);
            m_ProceduralDirectional = std::move(directional);
            m_ProceduralSpotLights  = std::move(spots);
            m_ProceduralAreaLights  = std::move(areas);
        }
        KANS_API Vfx::VfxWorld* GetVfxWorld() const;
        KANS_API AssetManager*  GetAssetManager() const;
        KANS_API void           SetAssetManager(AssetManager* assets);
        KANS_API void           Synchronize(bool updatePrefabs = true);
        KANS_API void           PrepareVideoTextures(RenderAssetCache&);
        // Includes the ECS generation, so UUID reuse cannot inherit a destroyed entity's motion.
        KANS_API uint64_t TemporalIdentity(UUID entity, UUID instanceRoot) const;
        // The frame retained by extraction while a new sprite or its texture is loading.
        KANS_API Ref<const class SpriteAsset> DisplayedSprite(entt::entity entity) const;
        KANS_API std::shared_ptr<TextLayoutCache> GetTextLayout(Entity entity) const;
        KANS_API void                             CollectSprites(std::vector<ViewSprite>&        output,
                                                                 const std::unordered_set<UUID>& hidden,
                                                                 RenderAssetCache*               cache        = nullptr,
                                                                 bool                            materialDrop = false,
                                                                 const std::unordered_set<UUID>* shadowOnly   = nullptr,
                                                                 std::vector<ViewSpriteMask>*    masks        = nullptr,
                                                                 const RenderView*               view = nullptr) const;
        KANS_API std::vector<ViewTextDraw> CollectTexts(const std::unordered_set<UUID>& hidden = {},
                                                        const RenderView*               view   = nullptr) const;
        KANS_API std::shared_ptr<UIInstance> GetUIInstance(Entity entity, bool world = false) const;
        KANS_API std::vector<ViewUI> CollectUIs(const RenderCamera&, const std::unordered_set<UUID>& hidden = {}) const;
        KANS_API void                Extract(RenderView& output, const RenderResource& settings) const;
        // Reuses a flattened snapshot from this frame's resource preparation.
        KANS_API void
        Extract(RenderView& output, const RenderResource& settings, const std::unordered_set<UUID>& hidden) const;
        KANS_API void                       ResolveVolumes(RenderView& view) const;
        mutable std::unordered_set<AssetID> MissingProfiles;
        KANS_API bool                       HasAuthoredSpotBeams() const;
        KANS_API void CollectLights(SceneInfo& output, const std::unordered_set<UUID>& hidden = {}) const;
        KANS_API void CacheVfxLight(const SceneInfo& info) const;
        std::shared_ptr<OcclusionMap> Cover;
        KANS_API void                 UpdateCover();
        KANS_API std::vector<DrawProxy> CollectDraws(UUID                            subtree = 0,
                                                     const std::unordered_set<UUID>& hidden  = {}) const;
        // Expands explicitly hidden roots to descendants in one traversal.
        KANS_API std::unordered_set<UUID> ResolveHiddenEntities(const std::unordered_set<UUID>& hidden) const;
        KANS_API std::vector<CameraPass>       Cameras() const;
        KANS_API ViewSorting                   CollectSorting(const RenderView& view) const;
        mutable std::unordered_set<uint32_t>   ReportedSortingLayers;
        KANS_API uint32_t                      LayersOf(UUID id) const;
        std::shared_ptr<struct ScriptPictures> Pictures;
        KANS_API void                          ReleaseScenePictures();
        KANS_API void                          RetirePicture(AssetID id);
        KANS_API void                          CollectScriptAssets(uint64_t* words, int count);
        KANS_API void CollectRibbons(RenderView& output, const std::unordered_set<UUID>& hidden) const;
        struct ScriptAssetInfo
        {
            std::string Kind, Name, Creator;
            size_t      Bytes;
        };
        KANS_API std::vector<ScriptAssetInfo> ScriptAssets() const;
        KANS_API std::unordered_set<UUID>      ResolveVisibility(RenderView& view) const;
        mutable uint32_t                       ReportedLayers = 0;
        KANS_API bool                          MatchesSubtree(UUID entity, UUID instanceRoot, UUID subtree) const;
        // Whether a part using `slot` survives the view's isolate list.
        KANS_API bool IsStaticShadowCaster(const DrawProxy& proxy) const;
        KANS_API std::unordered_set<UUID> CollectDynamicShadowEntities() const;
        KANS_API bool IsIsolated(const ViewHighlights& highlights, UUID entity, UUID instanceRoot, uint32_t slot) const;
        const Stats&                  GetStats() const { return m_Stats; }
        // Counts the scene's render-relevant changes (component patches, transforms, removals).
        uint64_t                      GetChangeCount() const { return m_ChangeCount; }
        uint64_t                      GetSpriteCollectionCount() const { return m_SpriteCollections; }
        KANS_API const std::vector<DrawProxy>& GetEntityDraws(entt::entity entity) const;
        void                          SetValidationEnabled(bool enabled) { m_Validate = enabled; }
        // Opt-in full reference extraction, including the mesh order index.
        KANS_API void                      Validate() const;
        DebugDraw                          Debug;
        RenderResource        Settings;
        std::filesystem::path              EnvironmentPath; // View/editor default for legacy scenes.
        std::filesystem::path              EnvironmentRoot; // Project directory; empty means current working directory.
        std::optional<EnvironmentSettings> Environment;     // Mirrored by Scene's setter; absent inherits defaults.

    private:
        struct Record
        {
            MeshSubmissionKey                 Sort;
            std::optional<ViewMeshSubmission> Mesh;
            MeshKey                           Key;
            Ref<const MeshAsset>              MeshSource; // Retain the last ready version while reimport loads.
            glm::mat4                         OutlineTransform {1};
            std::vector<DrawProxy>            Draws;
            std::optional<DirLight>           Directional;
            std::optional<PointLight>         Point;
            std::optional<SpotLight>          Spot;
            std::optional<AreaLight>          Area;
            std::optional<ViewSprite>         Sprite;
            mutable Ref<const class SpriteAsset> DisplayedSprite;
            mutable Ref<struct SpriteFits2D>     ShadowFits;
            size_t                            SpriteIndex = SIZE_MAX;
            std::vector<UUID>                 Ancestors;
        };
        Record                                   ExtractEntity(Entity entity) const;
        void                                     Dirty(entt::entity entity)
        {
            m_Dirty.insert(entity);
            ++m_ChangeCount;
        }
        void                                     AssetChanged(AssetID asset);
        Scene*                                                        m_Scene = nullptr;
        std::vector<DrawProxy>                                        m_ProceduralDraws;
        std::vector<PointLight>                                       m_ProceduralPointLights;
        std::vector<SpotLight>                                        m_ProceduralSpotLights;
        std::vector<AreaLight>                                        m_ProceduralAreaLights;
        std::optional<DirLight>                                       m_ProceduralDirectional;
        std::unordered_set<entt::entity>         m_Dirty;
        uint64_t                                 m_ChangeCount = 0;
        mutable uint64_t                                              m_SpriteCollections = 0;
        std::unordered_map<entt::entity, Record> m_Records;
        std::map<MeshSubmissionKey, entt::entity> m_Order;
        struct SpriteEntry
        {
            entt::entity  Handle;
            const Record* Proxy;
        };
        std::map<size_t, SpriteEntry>                                 m_SpriteOrder;
        std::vector<size_t>                                           m_SpritePositions;
        std::vector<std::pair<size_t, entt::entity>>                  m_SpriteReplacements;
        std::unordered_set<entt::entity>         m_Lights;
        std::unordered_map<AssetID, std::unordered_set<entt::entity>> m_MeshUsers;
        Stats                                                         m_Stats, m_PendingStats;
        bool                                                          m_Validate = false;
        struct TextRecord
        {
            std::shared_ptr<TextLayoutCache> Layout        = std::make_shared<TextLayoutCache>();
            bool                             WarnedMissing = false;
        };
        mutable std::unordered_map<entt::entity, TextRecord> m_TextRecords;
        struct UIRecord
        {
            AssetID                     ID;
            std::shared_ptr<UIInstance> Instance;
        };
        mutable std::map<std::pair<entt::entity, bool>, UIRecord> m_UIRecords;
        friend class Scene;
        friend Entity GetRenderFeatureCamera(const struct RenderFrame& frame);
    };
} // namespace Kans
