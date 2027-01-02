#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <algorithm>
#include <chrono>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string_view>
#include <unordered_set>
#include <entt.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Audio/Playback/AudioClipRegistry.h"
#include "Kans3D/Audio/AudioEvent.h"
#include "Kans3D/Core/Math/Bounds.h"
#include "Kans3D/Core/TimeStep.h"
#include "Kans3D/Core/UUID.h"
#include "Kans3D/Physics/PhysicsWorld.h"
#include "Kans3D/Renderer/Passes/PostProcessSettings.h"
#include "Kans3D/Renderer/Camera/Picture.h"
#include "Kans3D/UI/UIContext.h"
#include "Kans3D/Video/VideoPlayer.h"
#include "Environment/EnvironmentSettings.h"

namespace Kans
{
    namespace Vfx
    {
        class VfxWorld;
    }
    class AssetManager;
    class AssetChangeObserver;
    class MusicSetPlayer;
    struct MusicSetEvent;
    class RenderWorld;
    class RenderAssetCache;
    class VideoDecoder;
    class VideoClipAsset;
    struct VideoFrame;
    class MeshAsset;
    class MaterialParameterCollectionAsset;
    struct MaterialParameterUniforms;
    struct MaterialParameterDefinition;
    struct RuntimeMesh;
    struct EditableMesh;
    struct TransformComponent;
    struct AudioReverbZoneComponent;
    struct PrefabNodeOverride;
    struct PrefabAttachmentComponent;
    struct Bounds;
    struct MeshMaterialSlot;
    class Entity;
    class PhysicsWorld;
    class PhysicsWorld2D;
    struct SpringBoneJointState;
    struct SpringBoneUpdateCache;
    struct ClothRuntime;
    struct ClothUpdateCache;
    class DebugDraw;
    struct PhysicsSettings;
    struct SceneSnapshot;

    using EntityMap = std::unordered_map<UUID, Entity>;

    // How a runtime session runs the scene. Without scripts (an editor's physics-only
    // simulation), C# and native scripts are neither started nor updated; physics,
    // animation, timelines and audio run as in play.
    struct SceneRuntimeOptions
    {
        bool RunScripts = true;
    };

    struct SceneLoadState
    {
        std::vector<std::pair<UUID, AssetID>> Prefabs;
        AssetLoadRequests                     Assets;
        size_t                                PendingVfx = 0, PendingRayMaterials = 0;
        bool                                  PreparingRayMaterials = false;
        std::optional<AssetError>             VfxError;

        KANS_API size_t PendingCount() const;
        KANS_API bool   HasFailures() const;
        bool IsReady() const { return Prefabs.empty() && Assets.Items.empty() && !PendingVfx && !PreparingRayMaterials && !PendingRayMaterials && !VfxError; }
        KANS_API std::string Describe() const;
    };

    // the scene to the GamePlayer system
    class KANS_TYPE_API Scene : public Asset
    {

    public:
        KANS_API bool               SetMaterialParameterCollections(std::vector<AssetID> ids);
        const std::vector<AssetID>& GetMaterialParameterCollections() const { return m_MaterialCollectionIDs; }
        KANS_API Ref<const MaterialParameterCollectionAsset> GetMaterialParameterCollection(AssetID id) const;
        KANS_API const MaterialParameterDefinition*          FindMaterialParameter(std::string_view collection,
                                                                                   std::string_view name) const;
        KANS_API std::optional<glm::vec4> GetMaterialParameter(std::string_view collection,
                                                               std::string_view name) const;
        KANS_API bool SetMaterialParameter(std::string_view collection, std::string_view name, glm::vec4 value);
        KANS_API bool SetMaterialParameter(std::string_view collection, std::string_view name, float value);
        KANS_API std::shared_ptr<const MaterialParameterUniforms> CaptureMaterialParameters() const;

        std::optional<PictureSettings> PictureOverride;
        KANS_API PictureSettings       GetPicture() const;
        const PostProcessSettings& GetPostProcessSettings() const { return m_PostProcessSettings; }
        void SetPostProcessSettings(PostProcessSettings settings) { m_PostProcessSettings = settings.Validated(); }
        KANS_API Scene();
        KANS_API Scene(const std::string& name);
        KANS_API ~Scene();

        KANS_API void     OnUpdate(TimeStep ts);
        TimeStep          GetFrameTimeDelta() const { return m_FrameTimeDelta; }
        Vfx::VfxWorld&    GetVfxWorld() const { return *m_VfxWorld; }
        KANS_API void     UpdateVfxPreview(float delta, glm::vec3 camera = {});
        UIContext&        UI() { return m_UI; }
        const UIContext&  UI() const { return m_UI; }
        const UIViewport& GetUIViewport() const { return m_UIViewport; }
        KANS_API void     SyncScreens();
        KANS_API bool     PushScreen(UUID);
        KANS_API bool     PopScreen();
        KANS_API void     FlushScreens();
        KANS_API void     UpdateUI(const UIInputState&, const UIViewport&, float seconds);

        KANS_API void OnViewportResize(uint32_t width, uint32_t height);
        glm::uvec2 GetViewportSize() const { return {m_ViewportWidth, m_ViewportHeight}; }

        KANS_API Entity CreateEntity(const std::string name = std::string());
        KANS_API Entity CreateEntityWithID(UUID uuid, const std::string& name, bool runtimeMap);
        KANS_API void   DestroyEntity(Entity entity);
        void QueueDestroy(UUID id) { m_PendingDestroy.push_back(id); }
        bool PendingDestroy(UUID id) const
        {
            return std::find(m_PendingDestroy.begin(), m_PendingDestroy.end(), id) != m_PendingDestroy.end();
        }
        struct ScriptClock
        {
            double Seconds = 0, Unscaled = 0;
            uint64_t Frame = 0;
            float Delta = 0, RealDelta = 0, Fixed = 0, Scale = 1;
        };
        struct ScriptLine
        {
            glm::vec3 Start, End;
            glm::vec4 Color;
            float Duration;
        };
        ScriptClock Clock;
        std::vector<ScriptLine> ScriptLines;
        const std::vector<UUID>& RootOrder() const { return m_RootOrder; }
        KANS_API Entity          GetEntityByUUID(UUID uuid) const;

        // ---- hierarchy ----
        // Top-level entities in order.
        KANS_API std::vector<Entity> GetRootEntities() const;
        KANS_API std::vector<Entity> GetChildren(Entity entity) const;
        KANS_API Entity              GetParent(Entity entity) const;
        // True when `ancestor` is a (transitive) parent of `entity`.
        KANS_API bool IsDescendantOf(Entity entity, Entity ancestor) const;
        // Moves `entity` under `parent` (a null Entity: top level), before the
        // sibling `before` (null or not a sibling: last). With `keepWorld` the
        // local transform changes so the entity stays where it is. Returns false
        // when `parent` is the entity itself or one of its descendants.
        KANS_API bool SetParent(Entity entity, Entity parent, Entity before, bool keepWorld);
        // Appends `entity` to `parent`'s children, keeping its world transform.
        KANS_API bool SetParent(Entity entity, Entity parent);
        KANS_API glm::mat4 GetWorldTransform(Entity entity) const;
        // Sets the local transform so the entity ends up at `world`.
        KANS_API void SetWorldTransform(Entity entity, const glm::mat4& world);
        // Copies the entity with its children (new IDs), placed right after it.
        KANS_API Entity DuplicateEntity(Entity entity);
        KANS_API std::vector<Entity>       DuplicateEntities(const std::vector<Entity>& entities);
        KANS_API PrefabAttachmentComponent PrefabAttachment(Entity parent) const;
        KANS_API Entity                    PendingPrefabParent(const PrefabAttachmentComponent& attachment) const;

        // Nonblocking; also called by rendering and runtime updates.
        // Scene-thread snapshot of outstanding Product loads, prefab expansion and VFX pipeline preparation.
        KANS_API SceneLoadState GetLoadState() const;
        // Prime authored Product references and pump scene dependencies without advancing simulation.
        KANS_API void BeginLoad(std::shared_ptr<RenderHardware::Device> device     = {},
                                bool                                    prewarmVfx = true,
                                const std::vector<AssetID>*             prepared   = nullptr);
        KANS_API void
        PumpLoad(std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::time_point::max());
        KANS_API                  std::optional<AssetError>
                                  LoadAll(std::chrono::steady_clock::duration timeout = std::chrono::seconds(120));
        AssetRequestScope         TrackLoadRequests() const { return {m_PrefabAssets, m_LoadRequests}; }

        KANS_API void        SetPrefabAssetManager(AssetManager* assets);
        RenderWorld&         GetRenderWorld() const { return *m_RenderWorld; }
        KANS_API std::vector<AssetID> GetReferencedAssets() const;
        // Resolve CPU metadata, retaining prefab data while replacement assets load.
        KANS_API Ref<const MeshAsset> ResolveMesh(Entity entity) const;
        KANS_API Ref<const RuntimeMesh> ResolveEditableMesh(Entity entity) const;
        uint64_t               GetShapeComparisonCount() const { return m_ShapeComparisonCount; }
        uint64_t               GetEditableMeshBuildCount() const { return m_EditableMeshBuildCount; }
        KANS_API void
        UpdatePrefabs(std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::time_point::max(),
                      bool                                  queueDependencies = true);
        // Nonblocking asset preparation. Pose drives prefab skeleton entities.
        KANS_API bool IsEntityActive(Entity entity) const;
        KANS_API void SetEntityActive(Entity entity, bool active);
        KANS_API bool PrepareTimeline(Entity owner);
        KANS_API void UpdateTimelines(double seconds);
        KANS_API glm::vec4             TimelineFade() const;
        KANS_API TimelineAudioStats    GetTimelineAudioStats() const;
        AssetManager*                  GetAssetManager() const { return m_PrefabAssets; }
        KANS_API bool                  PrepareSpriteAnimator(Entity entity);
        KANS_API void                  StepSpriteAnimator(Entity entity, double seconds);
        KANS_API bool                  SpriteAnimationReady(Entity entity);
        KANS_API bool                  PrepareAnimator(Entity root);
        KANS_API void                  UpdateAnimations(double seconds);
        KANS_API void                  UpdateModelPoses();
        KANS_API Ref<const struct SkinningPose> GetSkinningPose(Entity entity) const;
        KANS_API Entity                         GetDeformationRoot(Entity entity) const;
        KANS_API void                           UpdateMaterialParameterDrivers();
        KANS_API void                           UpdateMaterialParameterDrivers(Entity entity);
        KANS_API bool PreviewAnimation(Entity root, size_t layer, uint32_t state, double time);
        KANS_API void ApplyAnimatorPose(Entity root, const struct AnimationPose& pose, double seconds = 0);
        KANS_API void EvaluatePoseIK(Entity, const struct SkeletonData&, struct AnimationPose&, double seconds = 0);
        KANS_API void ApplyDeferredIK(double seconds);
        KANS_API bool EvaluateAnchor(const struct SurfaceAnchorComponent&, struct SurfaceFrame&) const;
        KANS_API bool
        BindAnchor(struct SurfaceAnchorComponent&, glm::vec3 point, const glm::vec3* direction = nullptr) const;
        KANS_API void UpdateTransformConstraints(double seconds = 0);
        void BeginTransformConstraintFrame() { m_ConstraintsVisible = false; }
        KANS_API void ResetTransformConstraints();
        KANS_API bool ResolveConstraintSource(const struct TransformConstraintSource&, glm::mat4&) const;
        KANS_API bool SetParentOffset(Entity, size_t);
        KANS_API bool AddParentSource(Entity, struct ParentSource);
        KANS_API bool SwitchSpace(Entity, size_t);
        KANS_API bool SwitchSpace(Entity, UUID sourceID);
        KANS_API bool HandleSpaceEvent(Entity, const struct AnimationEvent&);
        KANS_API bool GetAimConstraintTarget(Entity, glm::vec3&) const;
        const std::vector<std::string>& GetConstraintWarnings() const { return m_ConstraintWarnings; }
        KANS_API void                   ApplyModelPose(Entity root,
                                                       const struct SkeletonData&,
                                                       const struct AnimationPose&,
                                                       const std::vector<UUID>& joints,
                                                       Ref<struct SkinningPose>&,
                                                       uint64_t& version,
                                                       bool      writeTransforms = true);
        KANS_API void                   ResetAnimator(Entity root);
        KANS_API void                   UpdateSpringBones(double seconds);
        KANS_API void                   UpdateCloth(double seconds);
        KANS_API bool                   BindCloth(Entity, Ref<const class ClothAsset>, Ref<const MeshAsset> mesh = {});
        // Binds `asset` in place of the component's stored asset until cleared (null), e.g. unsaved
        // painted maps; the asset must carry the component's AssetID. False when it does not bind.
        KANS_API bool       SetClothSourceOverride(Entity, Ref<const class ClothAsset>);
        void                SetSecondaryMotionPreviewEnabled(bool enabled) { SetSpringBonePreviewEnabled(enabled); }
        bool                IsSecondaryMotionPreviewEnabled() const { return IsSpringBonePreviewEnabled(); }
        KANS_API const ClothRuntime* GetClothState(Entity) const;
        KANS_API void                ResetSecondaryMotion(Entity scope);
        KANS_API void                ResetSecondaryMotion(); // Shared discontinuity hook for secondary-motion solvers.
        KANS_API void                SetSpringBonePreviewEnabled(bool);
        bool                        IsSpringBonePreviewEnabled() const { return m_SpringBonePreview; }
        KANS_API const SpringBoneJointState* GetSpringBoneJointState(Entity, size_t chain, size_t joint) const;
        KANS_API double                      GetSpringBoneInterpolationAlpha(Entity) const;
        KANS_API uint64_t                    GetSpringBoneSubstepCount(Entity) const;
        KANS_API glm::mat4          GetSpringBoneRenderTransform(Entity) const;
        void                        UpdatePrefabs(AssetManager& assets)
        {
            SetPrefabAssetManager(&assets);
            UpdatePrefabs();
        }
        KANS_API Entity      InstantiatePrefab(AssetID prefab, const glm::vec3& position = {}, UUID parent = 0);
        KANS_API Entity      GetPrefabInstanceRoot(Entity entity) const;
        static KANS_API UUID PrefabEntityUUID(UUID instance, const std::string& nodeKey);
        KANS_API std::vector<Entity> GetMeshEntities(Entity subtree) const;
        KANS_API std::vector<Entity> GetMeshEntities() const;
        KANS_API void                CapturePrefabOverrides();
        KANS_API void
        SetPrefabTransformOverride(Entity root, const std::string& key, const TransformComponent& transform);
        KANS_API void   SetPrefabMaterialOverride(Entity root, const std::string& key, uint32_t slot, AssetID material);
        KANS_API void   SetPrefabNodeRemoved(Entity root, const std::string& key, bool removed);
        KANS_API void   ClearPrefabOverride(Entity root, const std::string& key);
        KANS_API void   RestorePrefabNodes(Entity root);
        KANS_API void   ClearPrefabOverrides(Entity root);
        uint64_t GetPrefabExpansionCount() const { return m_PrefabExpansion; }
        KANS_API Bounds GetWorldBounds(Entity entity) const;
        // CPU-only pre-placement bounds; empty until the prefab/meshes are ready.
        KANS_API Bounds GetPrefabBounds(AssetID prefab, const glm::mat4& transform = glm::mat4(1));
        KANS_API std::vector<MeshMaterialSlot> GetMeshSlots(Entity entity) const;
        KANS_API void                          UpdateBounds();

        std::optional<RaycastHit>
        Raycast(glm::vec3 origin, glm::vec3 direction, float distance, const QueryFilter& f = {})
        {
            return m_PhysicsWorld ? m_PhysicsWorld->Raycast(origin, direction, distance, f) : std::nullopt;
        }
        void Explode(glm::vec3    position,
                     float        radius,
                     float        impulse,
                     FieldFalloff falloff         = FieldFalloff::Linear,
                     float        upwardsModifier = 0,
                     uint32_t     layerMask       = UINT32_MAX)
        {
            if (m_PhysicsWorld)
                m_PhysicsWorld->Explode(position, radius, impulse, falloff, upwardsModifier, layerMask);
        }
        std::vector<RaycastHit>
        RaycastAll(glm::vec3 origin, glm::vec3 direction, float distance, const QueryFilter& f = {})
        {
            return m_PhysicsWorld ? m_PhysicsWorld->RaycastAll(origin, direction, distance, f) :
                                    std::vector<RaycastHit> {};
        }
#define KANS_SCENE_QUERY(Name) \
    std::optional<RaycastHit> Name##Cast(const Physics::Name&       shape, \
                                         const Physics::WorldShape& pose, \
                                         glm::vec3                  direction, \
                                         float                      distance, \
                                         const QueryFilter&         f = {}) \
    { \
        return m_PhysicsWorld ? m_PhysicsWorld->Name##Cast(shape, pose, direction, distance, f) : std::nullopt; \
    } \
    std::vector<RaycastHit> Name##CastAll(const Physics::Name&       shape, \
                                          const Physics::WorldShape& pose, \
                                          glm::vec3                  direction, \
                                          float                      distance, \
                                          const QueryFilter&         f = {}) \
    { \
        return m_PhysicsWorld ? m_PhysicsWorld->Name##CastAll(shape, pose, direction, distance, f) : \
                                std::vector<RaycastHit> {}; \
    } \
    std::vector<UUID> Overlap##Name( \
        const Physics::Name& shape, const Physics::WorldShape& pose, const QueryFilter& f = {}) \
    { \
        return m_PhysicsWorld ? m_PhysicsWorld->Overlap##Name(shape, pose, f) : std::vector<UUID> {}; \
    }
        KANS_SCENE_QUERY(Sphere)
        KANS_SCENE_QUERY(Capsule)
        KANS_SCENE_QUERY(Box)
#undef KANS_SCENE_QUERY
        const EnvironmentSettings& GetEnvironmentSettings() const { return m_EnvironmentSettings; }
        bool                       HasEnvironmentSettings() const { return m_HasEnvironmentSettings; }
        // Validates and immediately notifies the render world, including map removal.
        KANS_API void SetEnvironmentSettings(EnvironmentSettings settings);
        template<typename Fn>
        void PatchEnvironmentSettings(Fn&& patch)
        {
            auto settings = m_EnvironmentSettings;
            patch(settings);
            if (settings != m_EnvironmentSettings)
                SetEnvironmentSettings(std::move(settings));
        }
        // Restore legacy inheritance from the view/editor, including default scales.
        KANS_API void ClearEnvironmentSettings();

        // ---- undo/redo (SceneSnapshot.h) ----
        KANS_API SceneSnapshot Capture() const;
        // Replaces every entity with the snapshot's; UUIDs are preserved.
        KANS_API void Restore(const SceneSnapshot& snapshot);
        KANS_API void AppendSnapshot(const SceneSnapshot& snapshot);
        KANS_API bool IsPersistent(Entity entity) const;
        KANS_API void SetPersistent(Entity entity, bool value);
        KANS_API bool AllowScriptCreation();
        std::string RuntimePath;

        KANS_API void OnRuntimeStart(const SceneRuntimeOptions& options = {});
        // The options of the running session (defaults outside one).
        const SceneRuntimeOptions& GetRuntimeOptions() const { return m_RuntimeOptions; }
        KANS_API void                     OnRuntimeSingleStep();
        KANS_API void                     GatherForceFields(ForceFieldSet&) const;
        PhysicsWorld2D*            GetPhysicsWorld2D() const { return m_PhysicsWorld2D.get(); }
        PhysicsWorld*              GetPhysicsWorld() const { return m_PhysicsWorld.get(); }
        KANS_API const PhysicsStatistics& GetPhysicsStatistics() const;
        KANS_API const PhysicsSettings&   GetPhysicsSettings() const;
        KANS_API double                   GetPhysicsInterpolationAlpha() const;
        KANS_API DebugDraw&               GetDebugDraw() const;
        // Debug drawing a viewer adds to the project's PhysicsSettings::DebugDraw while the scene
        // runs (e.g. an editor viewport's toggles); it is not saved with the scene or the project.
        void              SetPhysicsDebugView(PhysicsDebugFlags flags) { m_PhysicsDebugView = flags; }
        PhysicsDebugFlags GetPhysicsDebugView() const { return m_PhysicsDebugView; }
        KANS_API void     OnRuntimeStop();
        KANS_API void     OnRuntimePause();
        KANS_API void     OnRuntimeResume();
        // The engine must outlive its attachment to this scene.
        KANS_API void            SetTimeScale(float scale);
        float GetTimeScale() const { return m_TimeScale; }
        KANS_API void            SetAudioEngine(AudioEngine* engine);
        KANS_API void            PlayAudioSource(Entity entity);
        KANS_API bool            PlayMusicSet(Entity entity, double fadeSeconds = 0);
        KANS_API void            StopMusicSet(Entity entity, double fadeSeconds = 0);
        KANS_API MusicSetPlayer* GetMusicSetPlayer(Entity entity) const;
        KANS_API void            ListenToMusicSet(Entity entity, bool listen);
        KANS_API bool            ReadMusicSetEvent(Entity entity, MusicSetEvent& event);
        KANS_API void            StopAudioSource(Entity entity);
        // The clip must be ready in this scene's AssetManager. An invalid handle means no start.
        KANS_API AudioEventTriggerResult PlayEvent(AssetID event, const AudioEventParams& params = {});
        KANS_API AudioEventTriggerResult PlayEvent(Entity emitter, AssetID event, AudioEventParams params = {});
        KANS_API AudioEventTriggerResult PlayEvent(glm::vec3 position, AssetID event, AudioEventParams params = {});
        KANS_API AudioVoiceHandle        PlayOneShot(AssetID clip, const AudioOneShotParams& params = {});
        KANS_API AudioVoiceHandle        PlayOneShot(Entity entity, AssetID clip, AudioOneShotParams params = {});
        KANS_API AudioVoiceHandle        PlayOneShot(glm::vec3 position, AssetID clip, AudioOneShotParams params = {});
        struct VideoState
        {
            bool Playing = false;
            double Time = 0, Duration = 0;
        };
        KANS_API VideoState GetVideoState(Entity) const;
        KANS_API bool       PlayVideo(Entity);
        KANS_API void       PauseVideo(Entity);
        KANS_API void       StopVideo(Entity);
        KANS_API void       SeekVideo(Entity, double seconds);
        // Request through AssetManager first. False means the clip is still loading or invalid.
        // Subsequent renders poll an accepted preview, even with the edit clock stopped.
        KANS_API bool PreviewVideo(Entity, double seconds = 0);
        KANS_API void PreviewVideoPlayers(UUID timeline = 0, double seconds = 0, UUID manual = 0, bool offline = false);
        void SampleVideoPlayers(double seconds) { PreviewVideoPlayers(0, seconds, 0, true); }
        // Offline capture waits for the decoded frame spanning the current playback time.
        KANS_API std::optional<AssetError> WaitForVideoFrames(std::chrono::steady_clock::time_point deadline);
        KANS_API void                      EndVideoPreview(Entity);
        KANS_API VideoPlayerStats          GetVideoPlayerStats() const;
        // One player's stats (all zero when it has no decoder).
        KANS_API VideoPlayerStats GetVideoPlayerStats(Entity) const;
        KANS_API std::optional<double> GetVideoFrameTime(Entity) const;
        KANS_API std::string             GetVideoPlayerError(Entity) const;
        KANS_API void                    PauseAudioSource(Entity entity);
        KANS_API bool                    UnPauseAudioSource(Entity entity);
        KANS_API void                    SetAudioSourceTime(Entity entity, double seconds);
        KANS_API double                  GetAudioSourceTime(Entity entity) const;
        KANS_API void                    SyncAudioSource(Entity entity);
        KANS_API AssetType               GetAudioAssetType(AssetID asset) const;
        KANS_API void                    WarnAudioOnce(const std::string& message);
        KANS_API void                    WarnInvalidAudioAsset(const std::string& asset);
        KANS_API AudioEventTriggerResult PlayAudioAsset(AssetID asset, const AudioEventParams& params, Entity emitter);
        KANS_API bool                    IsAudioSourcePlaying(Entity entity) const;
        AudioEngine* GetAudioEngine() const { return m_AudioEngine; }
        // Between OnRuntimeStart and OnRuntimeStop (also while paused): sources play only then.
        bool IsAudioRunning() const { return m_AudioRunning; }
        // How many listeners the scene hears at once: the engine's limit (at most MaxAudioListeners,
        // which applies without an engine).
        KANS_API uint32_t GetAudioListenerCapacity() const;
        // The engine listener slot an Audio Listener gets: active listeners in entity UUID order fill
        // the slots up to the capacity. None for an inactive listener, one past the capacity or an
        // entity without the component.
        KANS_API std::optional<uint32_t> GetAudioListenerSlot(Entity entity) const;

        KANS_API Entity   GetCameraEntity();
        KANS_API uint32_t EffectiveRenderLayers(Entity entity) const;

        const std::string GetName() const { return m_Name; }
        void              SetName(const std::string& name) { m_Name = name; }

    private:
        KANS_API void UpdateAnimations(double seconds, std::optional<bool> externalClock);
        void UpdateVideoPlayers(double seconds);
        void RenderVideoTextures(RenderAssetCache&);
        struct VideoPlayback
        {
            Ref<const VideoClipAsset> Clip;
            Ref<VideoDecoder>         Decoder;
            AssetID                   RequestedClip;
            double                    GameTime = 0, Time = 0, UploadMilliseconds = 0;
            uint64_t                  Owner = 0, Stream = 0;
            bool                      Playing = true, Preview = false, Seek = false, Clear = false, HasTime = false;
            const VideoFrame*         Frame = nullptr;
            std::string               Error;
        };
        std::unordered_map<UUID, VideoPlayback> m_VideoPlayers;
        bool                                    PrepareVideo(Entity, VideoPlayback&);
        void                                    OnVideoPlayerRemoved(entt::registry&, entt::entity);
        template<typename T>
        KANS_API void OnComponentAdd(Entity entity, T& component);
        // Removes the entity from its parent's children or the root order.
        void              Detach(Entity entity);
        Entity            CopyEntity(Entity source, Entity parent, Entity before);
        void              DestroyNativeScriptInstances();
        bool              OwnsAudioSource(Entity entity) const;
        void              StartAudio();
        void              StopAudio();
        void              UpdateAudio(double seconds);
        void              UpdateMusicSets();
        bool              PrepareMusicSet(Entity entity, bool restart, bool reload, double fadeSeconds = 0);
        std::shared_ptr<AssetChangeObserver> m_MusicSetChanges;
        void               UpdateAudioListeners(double seconds);
        void               UpdateAudioZones(AudioListenerState* listeners, size_t listenerCount);
        KANS_API AudioEventTriggerResult     PlayEventAtEntity(Entity           emitter,
                                                               AssetID          event,
                                                               AudioEventParams params,
                                                               bool             followPoint);
        void              PrepareAudioSource(Entity entity);
        void              PushAudioSource(Entity entity, double seconds);
        AudioSpatialParams GetAudioSpatialParams(Entity entity) const;
        AudioEngine*      m_AudioEngine = nullptr;
        AudioClipRegistry m_AudioClips;
        struct EntityAudioEvent
        {
            AudioVoiceHandle Voice;
            entt::entity     Emitter;
            glm::vec3        PreviousPosition;
            bool             FollowPoint = false;
        };
        std::vector<EntityAudioEvent> m_EntityAudioEvents;
        struct AudioZoneScratch
        {
            const AudioReverbZoneComponent*      Zone;
            glm::mat4                            World;
            UUID                                 ID;
            size_t                               Bus;
            std::array<float, MaxAudioListeners> Gains {};
        };
        std::vector<AudioZoneScratch> m_AudioZones;
        bool                          m_AudioRunning = false, m_AudioPaused = false;
        float                           m_TimeScale = 1;
        std::unordered_set<std::string> m_WarnedAudioMessages;
        UIContext         m_UI;
        UIViewport        m_UIViewport;
        UUID                          m_AudioCamera = 0;
        glm::vec3         m_CameraAudioPosition {0};
        bool              m_HasCameraAudioPosition = false;

    private:
        void OnPhysicsJointRemoved(entt::registry&, entt::entity);
        void OnPhysicsComponentChanged(entt::registry&, entt::entity);
        void OnPhysicsBodyOwnershipChanged(entt::registry&, entt::entity);
        void OnPhysicsHierarchyChanged(entt::registry&, entt::entity);
        void OnPhysicsMeshChanged(entt::registry&, entt::entity);
        void OnPhysicsTransformChanged(entt::registry&, entt::entity);
        KANS_API void OnPhysicsPrefabChanged(entt::registry&, entt::entity);
        // P2: dispatch script OnFixedUpdate here, before PhysicsWorld::Step.
        void                                    DispatchFixedUpdate(double seconds);
        void                                    UpdatePhysics(double seconds);
        void                                    ReportSecondaryDrop(Entity, double seconds, float rate);
        void                                    RestoreSpringBoneTransforms();
        bool                                    m_SpringBonePreview = false;
        std::vector<std::pair<UUID, glm::quat>> m_SpringRenderRotations;
        glm::mat4                               SpringBoneRenderLocal(Entity) const;
        void                                    OnSpringBoneRemoved(entt::registry&, entt::entity);
        Ref<SpringBoneUpdateCache>              m_SpringBoneUpdate;
        Ref<ClothUpdateCache>                   m_ClothUpdate;
        bool                                    m_MotionSnapshotReady = false;
        void                                    PrepareMotionSnapshot();
        void                                    ResetClothMotion(Entity);
        void                                    OnClothRemoved(entt::registry&, entt::entity);
        void                                    ClearClothStreams();
        void                                    PublishClothStreams();
        uint64_t                                m_SecondaryMotionResetEpoch = 1;
        void                                    SynchronizePhysics2D();
        std::unique_ptr<PhysicsWorld2D>         m_PhysicsWorld2D;
        std::unique_ptr<PhysicsWorld>           m_PhysicsWorld, m_IKPreviewPhysics;
        // A private bake shares the open scene's diagnostic totals across simulation copies.
        Ref<PhysicsStatistics>                  m_EditorPhysicsStatistics = CreateRef<PhysicsStatistics>();
        double                                  m_PhysicsAccumulator = 0;
        bool                m_PhysicsPaused = false, m_PhysicsSingleStep = false, m_PhysicsWritingTransforms = false;
        SceneRuntimeOptions m_RuntimeOptions;
        PhysicsDebugFlags   m_PhysicsDebugView = PhysicsDebugFlags::None;
        void                OnRenderComponentChanged(entt::registry&, entt::entity entity);
        void                OnEditableMeshChanged(entt::registry&, entt::entity entity);
        struct EditableEntry
        {
            Ref<const RuntimeMesh> Mesh;
            std::optional<size_t>  ShapeKey;
        };
        void                                                                 ForgetEditableMesh(entt::entity handle);
        void SetEditableShapeKey(entt::entity handle, std::optional<size_t> key);
        mutable std::unordered_map<entt::entity, EditableEntry>              m_EditableMeshes;
        mutable std::unordered_map<size_t, std::unordered_set<entt::entity>> m_Shapes;
        mutable std::unordered_map<entt::entity, std::shared_ptr<const EditableMesh>> m_EditableSources;
        mutable uint64_t                                                              m_ShapeComparisonCount   = 0;
        mutable uint64_t                                                              m_EditableMeshBuildCount = 0;
        void                                 OnEditableMeshRemoved(entt::registry&, entt::entity entity);
        glm::mat4                            ConstraintLocalTransform(Entity) const;
        std::map<UUID, glm::quat>            m_ConstraintRotations, m_PreviousConstraintRotations;
        std::map<UUID, glm::vec3>            m_ConstraintPositions;
        enum class ConstraintVisit
        {
            Visiting,
            Valid,
            Invalid
        };
        std::map<UUID, ConstraintVisit>      m_ConstraintVisits;
        std::vector<std::string>             m_ConstraintWarnings;
        bool                                 m_ResetConstraintSmoothing = false;
        bool                                 m_ConstraintsVisible       = true;
        void                                 OnTransformChanged(entt::registry&, entt::entity entity);
        void OnPrefabRemoved(entt::registry&, entt::entity);
        void PublishNestedOverrides(Entity root);
        template<class Edit>
        void EditPrefabOverrides(Entity root, Edit edit);
        void                                 OnPrefabChanged(entt::registry&, entt::entity entity);
        void                                 DirtySubtree(Entity entity);
        void                                 DirtyBounds(Entity entity);
        void                                 TrackPrefabAssets(Entity root);
        void                                 PollAssetChanges();
        bool                                 m_SuppressNotifications = false;
        bool                                 m_DeferIK = false, m_IKHasSpringPose = false;
        std::unique_ptr<RenderWorld>         m_RenderWorld;
        std::shared_ptr<AssetChangeObserver> m_AssetChanges;
        void                                         BeginRuntime(const SceneRuntimeOptions& options);
        void QueueReferencedProducts(const std::vector<AssetID>* prepared = nullptr);
        struct RayPreparation;
        std::shared_ptr<RayPreparation>              m_QueueRayMaterials;
        mutable AssetLoadRequests                    m_LoadRequests;
        std::unordered_set<entt::entity>             m_PendingPrefabs;
        std::unordered_set<AssetID>                  m_QueuedPrefabProducts;
        std::unordered_map<entt::entity, AssetError> m_PrefabLoadErrors;
        uint64_t                                     m_PrefabExpansion = 0, m_PrefabLoadExpansion = 0;
        std::unordered_set<entt::entity>     m_DirtyPrefabs, m_CapturePrefabNodes, m_DirtyBounds;
        std::unordered_set<entt::entity>     m_DeferredPrefabNodes;
        void                                 CapturePendingPrefabEdits();
        std::vector<entt::entity>            m_PrefabUpdateScratch;
        std::unordered_map<AssetID, std::unordered_set<entt::entity>> m_PrefabAssetUsers;
        std::unordered_map<entt::entity, std::vector<AssetID>>        m_PrefabDependencies;
        struct ChildBounds
        {
            std::unordered_map<entt::entity, Bounds> Values;
            std::array<std::multiset<float>, 3>      Min, Max;
            void                                     Set(entt::entity child, const Bounds& bounds);
            Bounds                                   Aggregate() const;
        };
        std::unordered_map<entt::entity, ChildBounds> m_ChildBounds;
        AssetManager*                                 m_PrefabAssets      = nullptr;
        uint64_t                                      m_NextSubmissionOrder     = 1;
        bool                                          m_ReconcilingPrefab = false;
        bool                                          m_BatchingPrefabNodes = false;
        Entity CreateEntityInHierarchy(UUID uuid, const std::string& name, Entity parent);
        bool   ExpandPrefab(Entity root);
        bool   ApplyPrefabRows(Entity root);
        void   CapturePrefabRow(Entity root, Entity part, const std::string& key);
        friend class Vfx::VfxWorld;
        std::unique_ptr<Vfx::VfxWorld> m_VfxWorld;
        // EnTT keeps even empty component pools until the registry is destroyed.
        std::vector<std::shared_ptr<void>> m_ComponentLibraries;
        entt::registry                 m_Registry;
        std::unordered_set<UUID>         m_Persistent;
        std::unordered_set<entt::entity> m_Continuing;
        std::optional<unsigned>          m_UnloadCreations;
        bool                             m_CreationReported = false;
        void                             StartRuntimeEntities(bool switching);
        void                             EndSceneEntities();
        void                             AdoptRayMaterials(Scene& candidate);
        std::vector<UUID> m_PendingDestroy;
        std::unordered_set<entt::entity> m_DestroyingEntities;
        TimeStep                       m_FrameTimeDelta {1.f / 60.f};
        uint32_t                       m_ViewportWidth = 0, m_ViewportHeight = 0;
        std::string                    m_Name;
        struct ActiveMaterialParameters
        {
            Ref<const MaterialParameterCollectionAsset> Source;
            std::map<uint64_t, glm::vec4>               Overrides;
        };
        using MaterialParameterMap = std::map<AssetID, ActiveMaterialParameters>;
        bool ResolveMaterialParameterCollections(const std::vector<AssetID>&, MaterialParameterMap&) const;
        void RefreshMaterialParameterCollections() const;
        std::vector<AssetID>                                     m_MaterialCollectionIDs;
        mutable MaterialParameterMap                             m_ActiveMaterialParameters;
        mutable bool                                             m_MaterialParametersNeedRefresh = false;
        mutable std::shared_ptr<const MaterialParameterUniforms> m_MaterialParameterSnapshot;

        PostProcessSettings            m_PostProcessSettings;
        EnvironmentSettings            m_EnvironmentSettings;
        bool                           m_HasEnvironmentSettings = false;
        EntityMap                      m_EntityMap;
        std::vector<UUID>              m_RootOrder;
        std::vector<entt::entity>      m_SpriteUpdates;

    private:
        friend class Entity;
        friend class TimelinePlayer;
        std::vector<std::weak_ptr<glm::vec4>> m_TimelineFades;
        friend class RenderWorld;
        friend class PhysicsWorld;
        friend class PhysicsWorld2D;
        friend class RigidBake;
        friend class SceneSerializer;
        friend class ScenePlaySession;
        friend struct SceneClipboardAccess;
    };

} // namespace Kans
