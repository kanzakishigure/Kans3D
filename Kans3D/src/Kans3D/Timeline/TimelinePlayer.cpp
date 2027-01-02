#include "kspch.h"
#include <limits>
#include <glm/gtx/quaternion.hpp>
#include "Kans3D/Animation/ContactTracks.h"
#include "Kans3D/Animation/Retarget.h"
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Asset/Runtime/MaterialParameterCollection.h"
#include "Kans3D/Audio/Playback/MusicSetPlayer.h"
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/Physics/Cloth/ClothPlayback.h"
#include "Kans3D/Renderer/Shading/Deformation/Skinning.h"
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Scene/Serialization/SceneSnapshot.h"
#include "Kans3D/Script/ScriptEngine.h"
#include "Kans3D/Script/Bindings/ScriptTimeline.h"
#include "Kans3D/VFX/VfxWorld.h"
#include "Timeline.h"
#include "TimelineAudioPlayer.h"
#include "TimelineProperty.h"
namespace Kans
{
    namespace
    {
        void ResetBoundSecondaryMotion(Scene&                             scene,
                                       const TimelinePlayerComponent*     component,
                                       const TimelineData*                data,
                                       const std::map<std::string, UUID>& spawned)
        {
            if (!data)
                return;
            if (!data->Transforms.empty() || !data->Spaces.empty() || !data->Animations.empty() ||
                !data->Properties.empty() || !data->Patterns.empty())
                scene.ResetTransformConstraints();
            if (component)
                for (const auto& binding : data->Bindings)
                    if (auto found = component->Bindings.find(binding.ID); found != component->Bindings.end())
                        if (auto entity = scene.GetEntityByUUID(found->second))
                            scene.ResetSecondaryMotion(entity);
            for (const auto& [binding, id] : spawned)
                scene.ResetSecondaryMotion(scene.GetEntityByUUID(id));
        }
        // Editing a source list during preview must not resurrect removed slots on seek or stop.
        // Use live membership and order, but recover authored weights and offsets by local ID.
        MultiParentConstraintComponent SpaceBase(Entity e, const MultiParentConstraintComponent& captured)
        {
            auto result = captured;
            if (!e.HasComponent<MultiParentConstraintComponent>())
                return result;
            const auto& live = e.GetComponent<MultiParentConstraintComponent>().Sources;
            result.Sources.resize(live.size());
            for (size_t i = 0; i < live.size(); ++i)
            {
                if (i < captured.Sources.size() && captured.Sources[i].ID == live[i].ID)
                    continue;
                const auto index = captured.FindSource(live[i].ID);
                result.Sources[i] = index < captured.Sources.size() ? captured.Sources[index] : live[i];
            }
            return result;
        }
        AnimatorComponent RuntimeCopy(const AnimatorComponent& a)
        {
            AnimatorComponent b(a);
            b.Player        = a.Player;
            b.SkinPose      = a.SkinPose;
            b.JointEntities = a.JointEntities;
            b.Events        = a.Events;
            b.PreviewPose   = a.PreviewPose;
            b.PoseVersion   = a.PoseVersion;
            b.LastError     = a.LastError;
            return b;
        }
        template<class T>
        void Save(Entity e, std::optional<T>& value)
        {
            if (e.HasComponent<T>())
                value = e.GetComponent<T>();
        }
        template<class T>
        void Restore(Entity e, const std::optional<T>& value)
        {
            if (value)
            {
                if (e.HasComponent<T>())
                    e.SetComponent<T>(*value);
                else
                    e.AddComponent<T>(*value);
            }
            else if (e.HasComponent<T>())
                e.RemoveComponent<T>();
        }
        template<class T>
        Ref<const T> Load(Scene& scene, AssetID id)
        {
            if (auto assets = scene.GetAssetManager(); assets && id.IsValid())
            {
                auto loaded = assets->Load<T>(id);
                if (auto a = std::get_if<Ref<const T>>(&loaded))
                    return *a;
            }
            return {};
        }
    } // namespace
    namespace
    {
        // Evaluate is silent. The isolated scene never enters Play, advances an audio
        // clock or dispatches an event. Nested timelines also skip simulation here.
        thread_local Scene* inputScene = nullptr;
        struct InputScope
        {
            Scene* Previous = inputScene;
            explicit InputScope(Scene& scene) { inputScene = &scene; }
            ~InputScope() { inputScene = Previous; }
        };
        struct ReplayScene
        {
            Scene               World;
            Ref<TimelinePlayer> Player;
            std::vector<std::pair<UUID, Animator>> Animators;
        };
    } // namespace
    void ClothPlayback::BindInputs(Scene&                         source,
                                   UUID                           id,
                                   const TimelineData&            timeline,
                                   const TimelinePlayerComponent& director,
                                   const TimelinePlayer*          live)
    {
        auto  copy  = CreateRef<ReplayScene>();
        auto& world = copy->World;
        world.SetPrefabAssetManager(source.GetAssetManager());
        world.Restore(source.Capture());
        world.UpdatePrefabs();
        // Generated prefab animators are recreated by UpdatePrefabs, not serialized.
        auto collect = [&](auto&& self, Entity entity) -> void {
            if (entity.HasComponent<AnimatorComponent>() && entity.GetComponent<AnimatorComponent>().Enabled &&
                world.PrepareAnimator(entity))
                copy->Animators.emplace_back(entity.GetUUID(), *entity.GetComponent<AnimatorComponent>().Player);
            for (auto child : world.GetChildren(entity))
                self(self, child);
        };
        for (auto root : world.GetRootEntities())
            collect(collect, root);
        auto data = timeline;
        // The outer player already mapped its cursor through the CA6 warp.
        data.Warp.Keys.clear();
        data.Audio.clear();
        data.Events.clear();
        data.Particles.clear();
        data.Geometry.clear();
        auto  owner           = world.CreateEntity("Cloth input sampler");
        auto& component       = owner.AddComponent<TimelinePlayerComponent>(director);
        component.ClockSource = TimelineClockSource::Timeline;
        component.Source      = CreateRef<TimelineAsset>(std::move(data));
        auto& player          = copy->Player;
        player                = CreateRef<TimelinePlayer>(world, owner.GetUUID(), component.Source);
        if (live)
        {
            player->Clips     = live->Clips;
            player->Skeletons = live->Skeletons;
            player->Timelines = live->Timelines;
        }
        Current.Gravity = source.GetPhysicsSettings().Gravity;
        SampleInputs    = [copy, id](ClothPlayback& sim, double time) {
            auto&      scene = copy->World;
            InputScope scope(scene);
            for (const auto& [key, base] : copy->Animators)
            {
                auto animator = scene.GetEntityByUUID(key);
                if (!animator || !animator.HasComponent<AnimatorComponent>())
                    continue;
                // Match timeline absolute sampling. Advance a fresh controller with no
                // event or root-motion sink, then layer timeline clips over this pose.
                auto sample = base;
                sample.Advance(time);
                scene.ApplyAnimatorPose(animator, sample.GetPose());
            }
            if (!copy->Player->Evaluate(time))
                throw std::runtime_error(copy->Player->Error()->Message);
            auto target = scene.GetEntityByUUID(id);
            if (!target)
                throw std::runtime_error("Missing replay cloth binding");
            auto& state  = sim.Current;
            auto  center = scene.GetEntityByUUID(sim.Settings.Center);
            auto  root   = scene.GetDeformationRoot(target);
            state.SetFrame(
                scene.GetSkinningPose(target).get(),
                scene.GetSpringBoneRenderTransform(!state.Mesh->GetData().Skin.empty() && root ? root : target),
                center ? scene.GetWorldTransform(center) : glm::mat4(1));
            scene.GatherForceFields(sim.Fields);
            std::set<UUID> seen;
            size_t         count  = 0;
            auto           gather = [&](auto&& self, Entity e) -> void {
                if (!e || !scene.IsEntityActive(e) || !seen.insert(e.GetUUID()).second)
                    return;
                if (e.HasComponent<MotionColliderComponent>())
                {
                    const auto& motion = e.GetComponent<MotionColliderComponent>();
                    if (count == state.Colliders.size())
                        state.Colliders.emplace_back();
                    auto& col    = state.Colliders[count++];
                    auto  matrix = scene.GetWorldTransform(e);
                    // The solver interpolates these endpoints, including after a snapshot restore.
                    col.Previous = col.ID == e.GetUUID() ? col.Current : matrix;
                    col.Current  = matrix;
                    col.ID       = e.GetUUID();
                    col.Shape    = motion.Shape;
                    col.Inside   = motion.Inside;
                }
                for (auto child : scene.GetChildren(e))
                    self(self, child);
            };
            for (auto group : sim.Settings.ColliderGroups)
                gather(gather, scene.GetEntityByUUID(group));
            state.Colliders.resize(count);
        };
        SampleInputs(*this, 0);
        Current.Advance(Settings, Fields, 0, true);
        Save();
    }

    struct TimelineBoundState
    {
        std::optional<std::optional<PictureSettings>> Picture;
        struct ParticleState
        {
            UUID                       Entity {0};
            const Vfx::SystemInstance* Instance = nullptr;
            Ref<const VfxSystemAsset>  Source;
            size_t                     Section   = size_t(-1);
            double                     Time      = -1;
            bool                       WasActive = false, WasDesiredAge = false;
            Vfx::ParameterMap          Parameters;
        };
        std::map<std::string, ParticleState> Particles;
        void                                 ReleaseParticles(Scene& scene)
        {
            for (const auto& [binding, state] : Particles)
                if (auto instance = scene.GetVfxWorld().Find(state.Entity);
                    instance && instance == state.Instance && instance->Asset() == state.Source)
                {
                    instance->TimelineDesiredAge = state.WasDesiredAge;
                    instance->Deactivate();
                    scene.GetVfxWorld().ReleaseTimelinePreview(state.Entity);
                }
        }
        struct Entry
        {
            TransformComponent                                                            Transform;
            bool Moved = false, Activated = false, Posed = false, Spaced = false, Expanded = false;
            bool Geometry = false;
            bool SpriteAnimationActive = false;
            std::optional<ActiveComponent>                                                Active;
            std::optional<CameraComponent>                                                Camera;
            std::optional<LightEmission>                                                  Point, Directional;
            void RestoreEmission(Entity e) const
            {
                auto restore = [](LightEmission& light, const LightEmission& base) {
                    light.Color          = base.Color;
                    light.Intensity      = base.Intensity;
                    light.UseTemperature = base.UseTemperature;
                    light.DiffuseScale   = base.DiffuseScale;
                    light.SpecularScale  = base.SpecularScale;
                };
                if (Point && e.HasComponent<PointLightComponent>())
                    e.PatchComponent<PointLightComponent>([&](auto& light) { restore(light, *Point); });
                if (Directional && e.HasComponent<DirLightComponent>())
                    e.PatchComponent<DirLightComponent>([&](auto& light) { restore(light, *Directional); });
            }
            std::optional<PrefabInstanceComponent>                                        Prefab;
            std::optional<AnimatorComponent>                                              AnimatorData;
            std::optional<Animator>                                                       AnimatorValue;
            std::optional<ModelPoseComponent>                                             ModelPose;
            std::optional<MultiParentConstraintComponent>                                 MultiParentConstraint;
            std::optional<IKComponent>                                                    IK;
            Ref<IKRuntime>                                                                IKState;
            std::optional<MaterialParameterDriversComponent>                              Drivers;
            std::vector<std::pair<std::string, std::array<float, 4>>>                     Overrides;
            std::map<uint32_t, std::vector<std::pair<std::string, std::array<float, 4>>>> SlotOverrides;
            Ref<InstanceMaterialParameters>                                               Values;
            std::optional<InstanceMaterialParameters>                                     ValueCopy;
            std::map<uint32_t, Ref<InstanceMaterialParameters>>                           SlotValues;
            std::map<uint32_t, InstanceMaterialParameters>                                SlotValueCopies;
            std::optional<SkinningPose>                                                   Skin;
        };
        std::map<UUID, RigidBodyType>                     OriginalBodies;
        std::map<UUID, Ref<ClothPlayback>>                Simulations;
        void                                              ReleaseSimulation(Scene& scene)
        {
            for (auto [id, type] : OriginalBodies)
                if (auto e = scene.GetEntityByUUID(id); e && e.HasComponent<RigidBodyComponent>())
                    e.PatchComponent<RigidBodyComponent>([type = type](auto& body) { body.Type = type; });
            OriginalBodies.clear();
            for (const auto& [id, simulation] : Simulations)
                if (auto e = scene.GetEntityByUUID(id); simulation && e && e.HasComponent<ClothComponent>())
                    if (auto& runtime = e.GetComponent<ClothComponent>().Runtime; runtime && runtime->TimelineDriven)
                    {
                        runtime->TimelineDriven = false;
                        runtime->ResetPending   = true;
                    }
            Simulations.clear();
        }
        std::map<UUID, Entry>                             Entities;
        std::map<UUID, bool>                              Cameras;
        std::map<UUID, Animator>                          Bases;
        std::set<UUID>                                    EvaluatedAnimators;
        std::set<std::pair<UUID, std::string>>            Slots;
        void                                              ReleaseSprites(Scene& scene)
        {
            for (auto& [id, state] : Entities)
                if (state.SpriteAnimationActive)
                {
                    if (auto e = scene.GetEntityByUUID(id); e && e.HasComponent<SpriteAnimatorComponent>())
                        e.GetComponent<SpriteAnimatorComponent>().TimelineSprite = {};
                    state.SpriteAnimationActive = false;
                }
        }
        void ReleaseSlots(Scene& scene)
        {
            ReleaseSprites(scene);
            for (const auto& [id, slot] : Slots)
                if (auto e = scene.GetEntityByUUID(id); e && e.HasComponent<AnimatorComponent>())
                    if (auto& player = e.GetComponent<AnimatorComponent>().Player)
                        player->ClearTimelinePose(slot);
        }
        std::shared_ptr<glm::vec4> Fade;
        struct ScriptSample
        {
            uint64_t Handle = 0, Owner = 0;
            bool     Missing = false;
            void     Release()
            {
                Missing = false;
                if (Handle)
                    Handle = ScriptEngine::CinematicField(Handle, 0, 0, nullptr, nullptr, nullptr);
            }
            ~ScriptSample() { Release(); }
        };
        std::map<const TimelinePropertyTrack*, ScriptSample> ScriptSamples;
        bool                                                 HoldEndpoint = false;
        bool                                              LiveAdvance = false;
        using Pass                                                    = std::vector<std::pair<size_t, double>>;
        std::set<std::pair<Pass, size_t>>                 NestedEvents;
        std::optional<double>                             MusicClock;
        std::map<std::string, glm::vec4>                  MaterialParameters;
        // Paths refer to the immutable tracks in the player's source asset.
        std::map<UUID, AssetID>                                Sprites;
        std::map<UUID, AssetID>                                Outputs;
        std::map<std::pair<UUID, std::string_view>, glm::vec4> Properties;
        std::vector<std::pair<std::string, UUID>>              Bindings;
        struct AnimationBinding
        {
            Ref<const SkeletonAsset>      Skeleton;
            Ref<const AnimationClipAsset> Source;
            BoundAnimationClip            Clip;
            AssetID                       Profile;
            Ref<const AnimationClipAsset> Converted;
        };
        std::map<const TimelineAnimationSection*, AnimationBinding> AnimationBindings;
    };
    TimelinePlayerComponent::TimelinePlayerComponent(const TimelinePlayerComponent& c) :
        Timeline(c.Timeline), Bindings(c.Bindings), PlayOnStart(c.PlayOnStart), Loop(c.Loop), Speed(c.Speed),
        WrapMode(c.WrapMode), ClockSource(c.ClockSource), AudioClockTrack(c.AudioClockTrack),
        AudioOffset(c.AudioOffset), Source(c.Source)
    {}
    TimelinePlayerComponent& TimelinePlayerComponent::operator=(const TimelinePlayerComponent& c)
    {
        if (this != &c)
        {
            TimelinePlayerComponent copy(c);
            *this = std::move(copy);
        }
        return *this;
    }
    bool operator==(const TimelinePlayerComponent& a, const TimelinePlayerComponent& b)
    {
        return a.Timeline == b.Timeline && a.Bindings == b.Bindings && a.PlayOnStart == b.PlayOnStart &&
               a.Loop == b.Loop && a.Speed == b.Speed && a.WrapMode == b.WrapMode && a.ClockSource == b.ClockSource &&
               a.AudioClockTrack == b.AudioClockTrack && a.AudioOffset == b.AudioOffset;
    }
    TimelinePlayer::TimelinePlayer(Scene& scene, UUID owner, Ref<const TimelineAsset> source) :
        m_Scene(scene), m_Owner(owner), m_Source(std::move(source))
    {}
    TimelinePlayer::~TimelinePlayer() =
        default; // Scene owns destruction order; cleanup is explicit in Stop/runtime stop.
    TimelinePlayerComponent* TimelinePlayer::Component() const
    {
        if (m_Local)
            return m_Local.get();
        auto e = m_Scene.GetEntityByUUID(m_Owner);
        return e && e.HasComponent<TimelinePlayerComponent>() ? &e.GetComponent<TimelinePlayerComponent>() : nullptr;
    }
    bool TimelinePlayer::Fail(std::string_view text, std::string_view detail, const void* track)
    {
        if ((m_Root ? m_Root->m_Playing : m_Playing) && m_State)
        {
            auto& failure = m_Failures[track];
            if (failure.Seen)
                return false;
            failure.Seen         = true;
            std::string_view old = failure.Message;
            if (old.size() != text.size() + detail.size() || old.substr(0, text.size()) != text ||
                old.substr(text.size()) != detail)
            {
                failure.Message = std::string(text).append(detail);
                if (auto& report = m_Root ? m_Root->Diagnostic : Diagnostic)
                    report(failure.Message);
                else if (Log::GetCoreLogger())
                    CORE_WARN("Timeline: {}", failure.Message);
            }
            return false;
        }
        m_Error = AssetError {AssetErrorCode::InvalidData, "Timeline: " + std::string(text).append(detail)};
        return false;
    }
    uint64_t TimelinePlayer::Subscribe(EventSink sink)
    {
        auto id = m_NextToken++;
        m_Events.emplace(id, std::move(sink));
        return id;
    }
    uint64_t TimelinePlayer::SubscribeFinished(std::function<void()> sink)
    {
        auto id = m_NextToken++;
        m_Finished.emplace(id, std::move(sink));
        return id;
    }
    void TimelinePlayer::Unsubscribe(uint64_t token)
    {
        m_Events.erase(token);
        m_Finished.erase(token);
    }
    bool TimelinePlayer::CaptureEntity(UUID id)
    {
        if (m_State->Entities.count(id))
            return true;
        auto e = m_Scene.GetEntityByUUID(id);
        if (!e)
            return Fail("bound entity is missing");
        auto& s     = m_State->Entities[id];
        s.Transform = e.GetComponent<TransformComponent>();
        Save(e, s.Active);
        Save(e, s.Camera);
        Save(e, s.Prefab);
        Save(e, s.ModelPose);
        Save(e, s.Drivers);
        Save(e, s.MultiParentConstraint);
        Save(e, s.IK);
        if (s.IK)
            s.IKState = e.GetComponent<IKComponent>().Runtime;
        if (e.HasComponent<AnimatorComponent>())
        {
            const auto& a  = e.GetComponent<AnimatorComponent>();
            s.AnimatorData = RuntimeCopy(a);
            if (a.Player)
                s.AnimatorValue = *a.Player;
            if (a.SkinPose)
                s.Skin = *a.SkinPose;
        }
        else if (s.ModelPose && s.ModelPose->SkinPose)
            s.Skin = *s.ModelPose->SkinPose;
        if (s.Drivers)
        {
            const auto& d   = e.GetComponent<MaterialParameterDriversComponent>();
            s.Overrides     = d.Overrides;
            s.SlotOverrides = d.SlotOverrides;
            s.Values        = d.Values;
            s.SlotValues    = d.SlotValues;
            if (d.Values)
                s.ValueCopy = *d.Values;
            for (const auto& [slot, values] : d.SlotValues)
                if (values)
                    s.SlotValueCopies[slot] = *values;
        }
        for (auto child : m_Scene.GetChildren(e))
            if (!CaptureEntity(child.GetUUID()))
                return false;
        return true;
    }
    bool TimelinePlayer::CaptureBoundState()
    {
        if (m_State)
            return true;
        if (!m_Source || !Component())
            return Fail("missing asset or player component");
        auto valid = m_Local ? AnimationValidation {} :
                               ValidateTimelineTree(m_Source->GetData(), Component()->Timeline, [&](AssetID id) {
                                   auto& source = Timelines[id];
                                   if (!source)
                                       source = Load<TimelineAsset>(m_Scene, id);
                                   return source;
                               });
        if (auto e = std::get_if<AssetError>(&valid))
        {
            m_Error = *e;
            return false;
        }
        if (!m_Local && m_Children.empty())
        {
            auto build = [&](auto&& self, TimelinePlayer& parent) -> void {
                for (auto& s : parent.m_Source->GetData().Subsequences)
                {
                    auto child     = std::make_unique<TimelinePlayer>(m_Scene, m_Owner, Timelines.at(s.Child));
                    child->m_Root  = this;
                    child->m_Local = std::make_unique<TimelinePlayerComponent>();
                    child->m_Local->Timeline = s.Child;
                    child->Clips             = Clips;
                    child->Skeletons         = Skeletons;
                    child->AudioClips        = AudioClips;
                    child->ParticleSystems   = ParticleSystems;
                    self(self, *child);
                    parent.m_Children.push_back(std::move(child));
                }
            };
            build(build, *this);
        }
        m_State = std::make_unique<TimelineBoundState>();
        for (const auto& track : m_Source->GetData().Properties)
            if (track.Path.rfind("Camera.Picture", 0) == 0)
            {
                m_State->Picture.emplace(m_Scene.PictureOverride);
                break;
            }
        for (const auto& b : m_Source->GetData().Bindings)
            if (b.Kind == TimelineBindingKind::Possessable)
            {
                auto found = Component()->Bindings.find(b.ID);
                if (found != Component()->Bindings.end() && m_Scene.GetEntityByUUID(found->second))
                    CaptureEntity(found->second);
            }
        for (const auto& track : m_Source->GetData().Properties)
            if (const auto names = MaterialParameterPath(track.Path))
            {
                glm::vec4   base;
                const auto* parameter = m_Scene.FindMaterialParameter(names->first, names->second);
                if (!parameter || (track.UseTimelineTime && parameter->Type != MaterialParameterType::Scalar) ||
                    !TimelineProperty(m_Scene, {}, track.Path, base, false))
                    continue;
                m_State->MaterialParameters.emplace(track.Path, base);
            }
        return true;
    }
    void TimelinePlayer::RestoreCameras()
    {
        if (!m_State)
            return;
        for (const auto& [id, primary] : m_State->Cameras)
            if (auto e = m_Scene.GetEntityByUUID(id); e && e.HasComponent<CameraComponent>())
                e.GetComponent<CameraComponent>().Primary = primary;
        m_State->Cameras.clear();
    }
    void TimelinePlayer::RemoveSpawned()
    {
        for (const auto& [binding, id] : m_Spawned)
            if (auto e = m_Scene.GetEntityByUUID(id))
            {
                auto erase = [&](auto&& self, Entity node) -> void {
                    for (auto child : m_Scene.GetChildren(node))
                        self(self, child);
                    if (m_State)
                    {
                        m_State->Entities.erase(node.GetUUID());
                        m_State->Bases.erase(node.GetUUID());
                    }
                };
                erase(erase, e);
                m_Scene.DestroyEntity(e);
            }
        m_Spawned.clear();
    }
    void TimelinePlayer::RestoreChildren()
    {
        for (auto it = m_Children.rbegin(); it != m_Children.rend(); ++it)
        {
            auto& child = **it;
            if (!child.m_State)
                continue;
            child.RestoreChildren();
            const double cursor  = child.m_Time;
            const bool   playing = child.m_Playing;
            auto         audio   = std::move(child.m_Audio);
            auto         fired   = std::move(child.m_Fired);
            child.RestoreBoundState();
            child.m_Fired   = std::move(fired);
            child.m_Audio   = std::move(audio);
            child.m_Time    = cursor;
            child.m_Playing = playing;
        }
    }
    void TimelinePlayer::RestoreBoundState()
    {
        if (!m_Local)
        {
            RestoreChildren();
            m_Children.clear();
        }
        m_Audio.reset();
        m_Playing = false;
        RemoveSpawned();
        if (!m_State)
            return;
        m_State->ReleaseSimulation(m_Scene);
        // A section ending during playback releases its pose onto the current controller.
        // Only a scrub or reset should rewind that controller to the captured state.
        const bool liveExit = m_Root && m_Root->m_State && m_Root->m_State->LiveAdvance;
        if (liveExit)
            m_State->ReleaseSlots(m_Scene);
        RestoreCameras();
        for (auto& [path, value] : m_State->MaterialParameters)
            TimelineProperty(m_Scene, {}, path, value, true);
        for (const auto& [id, output] : m_State->Outputs)
            if (auto e = m_Scene.GetEntityByUUID(id); e && e.HasComponent<CameraComponent>())
                e.GetComponent<CameraComponent>().Output = output;
        for (const auto& [id, sprite] : m_State->Sprites)
            if (auto e = m_Scene.GetEntityByUUID(id); e && e.HasComponent<SpriteRendererComponent>())
                e.GetComponent<SpriteRendererComponent>().Sprite = sprite;
        for (auto& [key, value] : m_State->Properties)
            if (auto e = m_Scene.GetEntityByUUID(key.first))
            {
                if (key.second.rfind("Material.", 0) != 0)
                    TimelineProperty(m_Scene, e, std::string(key.second), value, true);
            }
        if (m_State->Picture)
            m_Scene.PictureOverride = *m_State->Picture;
        for (const auto& [binding, state] : m_State->Particles)
            if (auto instance = m_Scene.GetVfxWorld().Find(state.Entity);
                instance && instance == state.Instance && instance->Asset() == state.Source)
            {
                instance->TimelineDesiredAge = state.WasDesiredAge;
                instance->DeactivateImmediate();
                for (const auto& [name, value] : state.Parameters)
                    instance->Set(name, value);
                if (state.WasActive)
                    instance->Activate();
                m_Scene.GetVfxWorld().ReleaseTimelinePreview(state.Entity);
            }
        for (const auto& [id, s] : m_State->Entities)
            if (auto e = m_Scene.GetEntityByUUID(id))
            {
                auto keyed = [this, id = id](std::string_view prefix) {
                    auto it = m_State->Properties.lower_bound({id, prefix});
                    return it != m_State->Properties.end() && it->first.first == id &&
                           it->first.second.rfind(prefix, 0) == 0;
                };
                if (s.SpriteAnimationActive && e.HasComponent<SpriteAnimatorComponent>())
                    e.GetComponent<SpriteAnimatorComponent>().TimelineSprite = {};
                if (s.Geometry && e.HasComponent<GeometryCacheComponent>())
                {
                    e.GetComponent<GeometryCacheComponent>().Runtime.reset();
                    m_Scene.DirtySubtree(e);
                }
                if (s.Moved)
                    e.SetComponent<TransformComponent>(s.Transform);
                if (s.Activated && s.Active)
                    m_Scene.SetEntityActive(e, s.Active->Active);
                else if (s.Activated)
                {
                    m_Scene.SetEntityActive(e, true);
                    if (e.HasComponent<ActiveComponent>())
                        e.RemoveComponent<ActiveComponent>();
                }
                if (s.Camera && e.HasComponent<CameraComponent>() &&
                    (keyed("Camera.Exposure") || keyed("Camera.Aperture") || keyed("Camera.DepthOfField.") ||
                     keyed("Camera.ColorGrading.") || keyed("Camera.Lens.")))
                    e.GetComponent<CameraComponent>().SceneCamera.SetPostProcessOverride(
                        s.Camera->SceneCamera.GetPostProcessOverride());
                s.RestoreEmission(e);
                if (s.Expanded)
                    Restore(e, s.Prefab);
                if ((s.Posed || keyed("IK.")) && !(liveExit && m_State->Bases.count(id)))
                {
                    if (s.AnimatorData)
                    {
                        auto a = RuntimeCopy(*s.AnimatorData);
                        if (a.Player && s.AnimatorValue)
                            *a.Player = *s.AnimatorValue;
                        if (a.SkinPose && s.Skin)
                            *a.SkinPose = *s.Skin;
                        if (e.HasComponent<AnimatorComponent>())
                            e.GetComponent<AnimatorComponent>() = std::move(a);
                        else
                            e.AddComponent<AnimatorComponent>(std::move(a));
                    }
                    else if (e.HasComponent<AnimatorComponent>())
                        e.RemoveComponent<AnimatorComponent>();
                    if (e.HasComponent<AnimatorComponent>())
                        e.PatchComponent<AnimatorComponent>([](auto&) {});
                    Restore(e, s.ModelPose);
                    if (s.ModelPose && s.ModelPose->SkinPose && s.Skin)
                        *s.ModelPose->SkinPose = *s.Skin;
                }
                if (s.Spaced && s.MultiParentConstraint && e.HasComponent<MultiParentConstraintComponent>())
                    e.SetComponent<MultiParentConstraintComponent>(SpaceBase(e, *s.MultiParentConstraint));
                if (keyed("IK.") && s.IK && e.HasComponent<IKComponent>())
                    e.GetComponent<IKComponent>().Runtime = s.IKState;
                if (!keyed("Material."))
                    continue;
                Restore(e, s.Drivers);
                if (s.Drivers)
                {
                    auto& d         = e.GetComponent<MaterialParameterDriversComponent>();
                    d.Overrides     = s.Overrides;
                    d.SlotOverrides = s.SlotOverrides;
                    d.Values        = s.Values;
                    d.SlotValues    = s.SlotValues;
                    if (d.Values && s.ValueCopy)
                        *d.Values = *s.ValueCopy;
                    for (const auto& [slot, v] : s.SlotValueCopies)
                        if (d.SlotValues[slot])
                            *d.SlotValues[slot] = v;
                }
            }
        if (liveExit)
            for (const auto& [id, base] : m_State->Bases)
                if (auto e = m_Scene.GetEntityByUUID(id); e && e.HasComponent<AnimatorComponent>())
                    if (auto& player = e.GetComponent<AnimatorComponent>().Player)
                        m_Scene.ApplyAnimatorPose(e, player->GetPose());
        m_State.reset();
        if (!m_Local)
        {
            m_Failures.clear();
            m_Phases.clear();
        }
        m_Error.reset();
        m_Time      = 0;
        m_Entered   = false;
        m_Completed = false;
        m_Fired.clear();
        m_Scene.UpdateBounds();
    }
    bool TimelinePlayer::SetBinding(const std::string& name, UUID id)
    {
        if (!Component() || !m_Source || !id || !m_Scene.GetEntityByUUID(id))
            return false;
        const auto& bindings = m_Source->GetData().Bindings;
        const bool  byID = std::any_of(bindings.begin(), bindings.end(), [&](const auto& b) { return b.ID == name; });
        for (const auto& b : bindings)
            if ((byID ? b.ID : b.Name) == name)
            {
                if (b.Kind != TimelineBindingKind::Possessable)
                    return false;
                // Release the old actor before taking a new baseline, including while paused in preview.
                bool   playing = m_Playing, captured = bool(m_State), entered = m_Entered, completed = m_Completed;
                double time  = m_Time;
                auto               fired = m_Fired;
                TimelineBoundState previous;
                if (m_State)
                {
                    previous.NestedEvents = std::move(m_State->NestedEvents);
                    previous.MusicClock   = m_State->MusicClock;
                }
                RestoreBoundState();
                Component()->Bindings[b.ID] = id;
                if (captured && (!CaptureBoundState() || !Evaluate(time)))
                    return false;
                m_Time      = time;
                m_Playing   = playing;
                m_Entered   = entered;
                m_Completed = completed;
                m_Fired     = std::move(fired);
                if (m_State)
                {
                    m_State->NestedEvents = std::move(previous.NestedEvents);
                    m_State->MusicClock   = previous.MusicClock;
                }
                return true;
            }
        return false;
    }
    bool TimelinePlayer::EvaluateAnimation(const TimelineAnimationTrack& track, UUID id, double t)
    {
        auto e = m_Scene.GetEntityByUUID(id);
        if (!e)
            return true;
        Ref<const SkeletonAsset> skeleton;
        Animator*                animator = nullptr;
        if (e.HasComponent<AnimatorComponent>())
        {
            // An explicit play/scrub must work on a cold CPU asset cache on this call.
            auto&   authored   = e.GetComponent<AnimatorComponent>();
            AssetID skeletonID = authored.Skeleton;
            if (!skeletonID.IsValid() && e.HasComponent<PrefabInstanceComponent>())
            {
                const auto& prefab = e.GetComponent<PrefabInstanceComponent>();
                if (prefab.Source)
                    skeletonID = prefab.Source->GetMeshData().Skeleton;
            }
            if (!authored.SkeletonSource && skeletonID.IsValid())
                authored.SkeletonSource = Load<SkeletonAsset>(m_Scene, skeletonID);
            if (!authored.InlineController && !authored.ControllerSource && authored.Controller.IsValid())
                authored.ControllerSource = Load<AnimationControllerAsset>(m_Scene, authored.Controller);
            const auto* controller = authored.InlineController ? &*authored.InlineController :
                                     authored.ControllerSource ? &authored.ControllerSource->GetData() :
                                                                 nullptr;
            if (controller)
                for (const auto& motion : controller->Motions)
                    if (motion.Clip.IsValid() && !motion.InlineClip && !authored.ClipSources.count(motion.Clip))
                    {
                        auto source = Load<AnimationClipAsset>(m_Scene, motion.Clip);
                        if (!source)
                            return Fail("missing controller clip ", track.Binding, &track);
                        authored.ClipSources[motion.Clip] = source;
                    }
            if (!m_Scene.PrepareAnimator(e))
                return Fail("cannot prepare Animator ", track.Binding, &track);
            auto& a  = e.GetComponent<AnimatorComponent>();
            skeleton = a.SkeletonSource;
            if (!m_State->Bases.count(id))
                m_State->Bases.emplace(id, *a.Player);
            if (m_State->EvaluatedAnimators.insert(id).second && !m_State->LiveAdvance)
            {
                *a.Player = m_State->Bases.at(id);
                a.Player->Advance(t);
            }
            animator = a.Player.get();
        }
        else
        {
            AssetID skeletonID;
            for (const auto& b : m_Source->GetData().Bindings)
                if (b.ID == track.Binding)
                    skeletonID = b.Skeleton;
            if (e.HasComponent<ModelPoseComponent>())
                skeleton = e.GetComponent<ModelPoseComponent>().SkeletonSource;
            if (!skeleton && e.HasComponent<IKComponent>())
            {
                const auto& c = e.GetComponent<IKComponent>();
                skeleton      = c.SkeletonSource;
                if (!skeletonID.IsValid())
                    skeletonID = c.Skeleton;
            }
            if (!skeleton && e.HasComponent<ShapeKeysComponent>())
            {
                const auto& c = e.GetComponent<ShapeKeysComponent>();
                skeleton      = c.SkeletonSource;
                if (!skeletonID.IsValid())
                    skeletonID = c.Skeleton;
            }
            if (!skeletonID.IsValid() && e.HasComponent<PrefabInstanceComponent>())
            {
                const auto& c = e.GetComponent<PrefabInstanceComponent>();
                if (c.Source)
                    skeletonID = c.Source->GetMeshData().Skeleton;
            }
            if (!skeletonID.IsValid())
            {
                auto mesh = m_Scene.ResolveMesh(e);
                if (!mesh && e.HasComponent<MeshComponent>() && m_Scene.GetAssetManager())
                {
                    Load<MeshAsset>(m_Scene, e.GetComponent<MeshComponent>().Mesh);
                    mesh = m_Scene.ResolveMesh(e);
                }
                if (mesh)
                    skeletonID = mesh->GetData().Skeleton;
            }
            if (!skeleton && skeletonID.IsValid())
            {
                if (!Skeletons.count(skeletonID))
                    Skeletons[skeletonID] = Load<SkeletonAsset>(m_Scene, skeletonID);
                skeleton = Skeletons[skeletonID];
            }
        }
        if (!skeleton)
            return Fail("animation binding has no skeleton ", track.Binding, &track);
        AnimationPose mixed;
        RestPose(skeleton->GetData(), mixed);
        // Normalize automatic overlap weights before authored envelopes. Three-way overlaps
        // must not expose the underlying state machine merely because pairwise products sum below one.
        auto overlapWeight = [&](const TimelineAnimationSection& section) {
            float weight = 1;
            for (const auto& other : track.Clips)
                if (!other.Partial() && &other != &section && other.Start != section.Start &&
                    TimelineRange {other.Start, other.End}.Contains(t, m_Source->GetData().Length))
                {
                    if (other.Start < section.Start)
                    {
                        double end = std::min(section.End, other.End);
                        weight *= float(std::clamp((t - section.Start) / (end - section.Start), 0.0, 1.0));
                    }
                    else
                    {
                        double end = std::min(section.End, other.End);
                        weight *= float(std::clamp((end - t) / (end - other.Start), 0.0, 1.0));
                    }
                }
            return weight;
        };
        float automaticTotal = 0;
        for (const auto& section : track.Clips)
            if (TimelineRange {section.Start, section.End}.Contains(t, m_Source->GetData().Length))
                if (!section.Partial())
                    automaticTotal += overlapWeight(section);
        struct Overlay
        {
            AnimationPose      Sample, Reference;
            std::vector<float> Joints, Morphs;
            float              Weight;
            bool               Additive;
        };
        std::vector<Overlay> overlays;
        float total = 0;
        for (const auto& section : track.Clips)
            if (TimelineRange {section.Start, section.End}.Contains(t, m_Source->GetData().Length))
            {
                if (!Clips.count(section.Clip) && e.HasComponent<AnimatorComponent>())
                {
                    auto& sources = e.GetComponent<AnimatorComponent>().ClipSources;
                    if (auto found = sources.find(section.Clip); found != sources.end())
                        Clips[section.Clip] = found->second;
                }
                if (!Clips.count(section.Clip))
                    Clips[section.Clip] = Load<AnimationClipAsset>(m_Scene, section.Clip);
                auto source = Clips[section.Clip];
                if (!source)
                    return Fail("missing animation clip ", track.Binding, &track);
                const auto& clip = source->GetData();
                double      out  = section.ClipOut == 0 ? clip.Duration : section.ClipOut;
                if (section.ClipIn >= out || out > clip.Duration)
                    return Fail("clip trim exceeds duration ", track.Binding, &track);
                float weight = 1;
                if (section.BlendIn > 0)
                    weight = std::min(weight, float((t - section.Start) / section.BlendIn));
                if (section.BlendOut > 0)
                    weight = std::min(weight, float((section.End - t) / section.BlendOut));
                weight *= section.Weight;
                if (!section.Partial() && automaticTotal > 0)
                    weight *= overlapWeight(section) / automaticTotal;
                if (weight <= 0)
                    continue;
                AnimationPose sample;
                auto&         binding = m_State->AnimationBindings[&section];
                auto          profileID = section.RetargetProfile;
                if (!profileID.IsValid() && animator)
                    profileID = e.GetComponent<AnimatorComponent>().RetargetProfile;
                if (binding.Skeleton != skeleton || binding.Source != source || binding.Profile != profileID)
                {
                    Ref<const AnimationClipAsset> converted;
                    if (profileID.IsValid())
                    {
                        auto resolved = animator && section.RetargetProfile.IsValid() && animator->ResolveProfile ?
                                            animator->ResolveProfile(profileID) :
                                            Animator::RigPair {};
                        auto profile  = resolved.Profile ? resolved.Profile :
                                        animator && !section.RetargetProfile.IsValid() ?
                                                           animator->Profile :
                                                           Load<RetargetProfileAsset>(m_Scene, profileID);
                        if (!profile)
                            return Fail("missing retarget profile ", track.Binding, &track);
                        auto& p = profile->GetData();
                        if (section.Clip.GetSourceID() != p.Target.Skeleton.GetSourceID() &&
                            p.Source.Skeleton != p.Target.Skeleton)
                        {
                            auto rig = resolved.Source ? resolved.Source :
                                       animator && profile == animator->Profile ?
                                                         animator->SourceRig :
                                                         Load<SkeletonAsset>(m_Scene, p.Source.Skeleton);
                            if (!rig)
                                return Fail("missing source skeleton ", track.Binding, &track);
                            try
                            {
                                converted = CreateRef<AnimationClipAsset>(
                                    BakeRetarget(p,
                                                 rig->GetData(),
                                                 skeleton->GetData(),
                                                 clip,
                                                 {},
                                                 animator ? FindClipRetarget(animator->Retargets, &clip) : nullptr));
                            }
                            catch (const std::exception& ex)
                            {
                                return Fail(ex.what(), {}, &track);
                            }
                        }
                    }
                    binding = {skeleton,
                               source,
                               BindAnimationClip(skeleton->GetData(), converted ? converted->GetData() : clip),
                               profileID,
                               converted};
                }
                const auto& bound = binding.Clip;
                const auto  clipTime =
                    std::clamp(section.ClipIn + (t - section.Start) * section.Speed, section.ClipIn, out);
                SampleAnimation(skeleton->GetData(), bound, clipTime, false, sample);
                if (animator)
                    if (auto settings = FindClipRetarget(animator->Retargets, bound.Clip))
                        ApplyClipRetarget(skeleton->GetData(), bound, *settings, clipTime, sample);
                if (section.Partial())
                {
                    const auto& rig   = skeleton->GetData();
                    auto&       layer = overlays.emplace_back();
                    layer.Sample      = std::move(sample);
                    layer.Weight      = weight;
                    layer.Additive    = section.Additive;
                    float fallback    = section.Mask.empty() && section.Properties.empty() ? 1.f : 0.f;
                    layer.Joints.assign(rig.Joints.size(), fallback);
                    layer.Morphs.assign(rig.ShapeKeys.size(), fallback);
                    for (auto& entry : section.Mask)
                    {
                        int index = rig.FindJoint(entry.Joint);
                        if (index < 0)
                            return Fail("unknown mask joint ", entry.Joint, &track);
                        for (int j = index; j < int(rig.Joints.size()); ++j)
                        {
                            int ancestor = j;
                            while (entry.IncludeChildren && ancestor > index)
                                ancestor = rig.Joints[ancestor].Parent;
                            if (ancestor == index)
                                layer.Joints[j] = entry.Weight;
                        }
                    }
                    for (auto& name : section.Properties)
                    {
                        int index = rig.FindShapeKey(name);
                        if (index < 0)
                            return Fail("unknown shape key ", name, &track);
                        layer.Morphs[index] = 1;
                    }
                    if (section.Additive)
                    {
                        if (section.ReferenceTime > clip.Duration)
                            return Fail("reference exceeds clip duration ", track.Binding, &track);
                        SampleAnimation(rig, bound, section.ReferenceTime, false, layer.Reference);
                        if (animator)
                            if (auto settings = FindClipRetarget(animator->Retargets, bound.Clip))
                                ApplyClipRetarget(rig, bound, *settings, section.ReferenceTime, layer.Reference);
                    }
                    continue;
                }
                if (total == 0)
                    mixed = std::move(sample);
                else
                    BlendAnimationPoses(mixed, sample, weight / (total + weight), mixed);
                total += weight;
            }
        auto apply = [&](AnimationPose& base) {
            for (auto& layer : overlays)
            {
                // Copy back selected channels only. Even normalizing an untouched quaternion can change bits.
                auto result = base;
                if (layer.Additive)
                    AddAnimationPose(result, layer.Sample, layer.Reference, layer.Weight, layer.Joints, layer.Morphs);
                else
                    BlendAnimationPoses(base, layer.Sample, layer.Weight, result, layer.Joints, layer.Morphs);
                for (size_t j = 0; j < layer.Joints.size(); ++j)
                    if (layer.Joints[j] > 0)
                        base.Local[j] = result.Local[j];
                for (size_t k = 0; k < layer.Morphs.size(); ++k)
                    if (layer.Morphs[k] > 0)
                    {
                        base.MorphWeights[k]   = result.MorphWeights[k];
                        base.MorphInfluence[k] = layer.Additive ? 1.f : result.MorphInfluence[k];
                    }
            }
        };
        if (animator)
        {
            std::string slot = track.Slot;
            if (slot.empty())
            {
                for (const auto& s : animator->GetActions())
                    if (s.Slot == "Timeline")
                        slot = s.Slot;
                if (slot.empty())
                    for (const auto& s : animator->GetActions())
                        if (!s.Slot.empty())
                        {
                            slot = s.Slot;
                            break;
                        }
            }
            if (slot.empty())
                slot = "Timeline";
            if (total > 0)
            {
                if (!animator->SetTimelinePose(slot, mixed, std::min(total, 1.f)))
                    return Fail("Animator has no requested slot ", slot, &track);
            }
            else
                animator->ClearTimelinePose(slot);
            m_State->Slots.emplace(id, slot);
            if (!overlays.empty())
            {
                apply(animator->MutablePose());
                BuildModelPose(skeleton->GetData(), animator->MutablePose());
                const auto& component = e.GetComponent<AnimatorComponent>();
                if (!component.InlineController && !component.ControllerSource &&
                    !animator->SetTimelinePose(slot, animator->GetPose(), 1))
                    return Fail("Animator has no requested slot ", slot, &track);
                if (m_State->HoldEndpoint && (component.InlineController || component.ControllerSource))
                    for (const auto& layer : overlays)
                        animator->HoldTimelineChannels(slot, layer.Joints, layer.Morphs);
            }
            m_Scene.ApplyAnimatorPose(e, animator->GetPose());
        }
        else
        {
            // A second, masked track can also layer on a plain model without an Animator.
            bool previous = !m_State->EvaluatedAnimators.insert(id).second;
            if (total == 0 && std::all_of(track.Clips.begin(), track.Clips.end(), [](auto& c) { return c.Partial(); }))
            {
                const auto& captured   = m_State->Entities.at(id).ModelPose;
                auto*       underlying = previous && e.HasComponent<ModelPoseComponent>() ?
                                             &e.GetComponent<ModelPoseComponent>() :
                                         captured ? &*captured :
                                                    nullptr;
                if (underlying && underlying->SkeletonSource == skeleton &&
                    underlying->Pose.Local.size() == mixed.Local.size() &&
                    underlying->Pose.MorphWeights.size() == mixed.MorphWeights.size())
                    mixed = underlying->Pose;
            }
            else if (total < 1)
            {
                AnimationPose rest;
                RestPose(skeleton->GetData(), rest);
                BlendAnimationPoses(rest, mixed, total, mixed);
            }
            apply(mixed);
            if (!m_Scene.m_DeferIK)
                m_Scene.EvaluatePoseIK(e, skeleton->GetData(), mixed);
            else
                BuildModelPose(skeleton->GetData(), mixed);
            if (!e.HasComponent<ModelPoseComponent>())
                e.AddComponent<ModelPoseComponent>();
            auto& state          = e.GetComponent<ModelPoseComponent>();
            state.SkeletonSource = skeleton;
            state.Pose           = mixed;
            state.JointEntities.resize(skeleton->GetData().Joints.size());
            for (size_t j = 0; j < state.JointEntities.size(); ++j)
                state.JointEntities[j] = Scene::PrefabEntityUUID(id, skeleton->GetData().Joints[j].NodeKey);
            m_Scene.ApplyModelPose(
                e, skeleton->GetData(), mixed, state.JointEntities, state.SkinPose, state.PoseVersion);
        }
        return true;
    }
    bool TimelinePlayer::EvaluateParticles(const TimelineParticleTrack& track, UUID id, double time)
    {
        auto entity = m_Scene.GetEntityByUUID(id);
        if (!entity.HasComponent<ParticleSystemComponent>())
            return Fail("particle track requires ParticleSystemComponent ", track.Binding, &track);
        auto& world    = m_Scene.GetVfxWorld();
        auto  instance = world.Find(id);
        if (!instance)
        {
            auto system = entity.GetComponent<ParticleSystemComponent>().System;
            auto found  = ParticleSystems.find(system);
            Ref<const VfxSystemAsset> source;
            if (found != ParticleSystems.end())
                source = found->second;
            else if (auto manager = m_Scene.GetAssetManager(); manager && system.IsValid())
            {
                auto result = manager->Request<VfxSystemAsset>(system);
                if (result.State == AssetLoadState::Loading)
                {
                    m_WaitingForAssets = true;
                    return true;
                }
                if (result.IsReady())
                    source = result.Asset;
            }
            if (!source)
                return Fail("particle track asset missing ", track.Binding, &track);
            if (!world.Bind(entity, source, true))
                return Fail("particle track cannot start ", track.Binding, &track);
            instance = world.Find(id);
        }
        if (auto validation = ValidateTimelineParticleParameters(track, *instance->Asset());
            auto error      = std::get_if<AssetError>(&validation))
        {
            world.ReleaseTimelinePreview(id);
            if (m_Playing)
                return Fail(error->Message, {}, &track);
            m_Error = *error;
            return false;
        }
        auto& state = m_State->Particles[track.Binding];
        if (state.Instance != instance || state.Entity != id || state.Source != instance->Asset())
        {
            state               = {};
            state.Entity        = id;
            state.Instance      = instance;
            state.Source        = instance->Asset();
            state.WasActive     = instance->IsActive();
            state.WasDesiredAge = instance->TimelineDesiredAge;
            for (const auto& p : track.Parameters)
                state.Parameters[p.Name] = instance->Get(p.Name, p.Type);
            instance->DeactivateImmediate();
        }
        instance->TimelineDesiredAge = track.DesiredAge;
        auto parameters              = [&](double t) {
            for (const auto& p : track.Parameters)
                instance->Set(p.Name, Vfx::Value::Vector(p.Curve.Sample(t, state.Parameters.at(p.Name).Data), p.Type));
        };
        size_t selected = size_t(-1);
        for (size_t i = 0; i < track.Sections.size(); ++i)
            if (time >= track.Sections[i].Start)
                selected = i;
        if (selected == size_t(-1))
        {
            if (state.Time < 0 || state.Section != selected)
                instance->DeactivateImmediate();
        }
        else
        {
            const auto& section = track.Sections[selected];
            bool        changed =
                state.Section != selected || (state.Time >= section.End && time < section.End &&
                                              (!track.DesiredAge || section.OnEnd == TimelineParticleOnEnd::Kill));
            if (track.DesiredAge)
            {
                const double duration = section.End - section.Start;
                const bool   kill     = time >= section.End && section.OnEnd == TimelineParticleOnEnd::Kill;
                if (kill)
                {
                    if (changed || state.Time < section.End)
                        instance->DeactivateImmediate();
                }
                else
                {
                    // Re-evaluate curves at every historical tick, so replay equals straight fixed-step playback.
                    parameters(section.Start);
                    instance->SeekAge(time - section.Start,
                                      track.FixedTick,
                                      track.MaxSimulationTime,
                                      m_Scene.GetWorldTransform(entity),
                                      changed,
                                      [&](double age) {
                                          parameters(section.Start + age);
                                          if (age + track.FixedTick * 1e-6 >= duration)
                                              instance->Deactivate();
                                      });
                    if (time >= section.End)
                        instance->Deactivate();
                }
            }
            else if (time >= section.End)
            {
                if (section.OnEnd == TimelineParticleOnEnd::Finish)
                    instance->Deactivate();
                else if (changed || state.Time < section.End)
                    instance->DeactivateImmediate();
            }
            else if (changed || time < state.Time)
            {
                parameters(time);
                instance->Activate();
            }
        }
        state.Section = selected;
        state.Time    = time;
        parameters(time);
        return true;
    }
    bool TimelinePlayer::Evaluate(double t)
    {
        if (!std::isfinite(t))
            return Fail("non-finite evaluation time");
        if (!CaptureBoundState())
            return false;
        if (m_Root)
            m_State->LiveAdvance = m_Root->m_State->LiveAdvance;
        if (!m_State->LiveAdvance)
            ResetBoundSecondaryMotion(m_Scene, Component(), &m_Source->GetData(), m_Spawned);
        m_Error.reset();
        for (auto& entry : m_Failures)
            entry.second.Seen = false;
        m_WaitingForAssets = false;
        const auto& data = m_Source->GetData();
        m_State->HoldEndpoint = m_Root ? m_Root->m_State->HoldEndpoint :
                                         m_Playing && t == data.Length && Component() && !Component()->Loop &&
                                             Component()->WrapMode == TimelineWrapMode::Hold;
        t                  = std::clamp(TimelineMap(data.Warp, std::clamp(t, 0.0, data.Length)), 0.0, data.Length);
        if (data.Fade && !data.Fade->Curve.Keys.empty())
        {
            auto& fade   = m_State->Fade;
            auto& layers = m_Scene.m_TimelineFades;
            if (!fade)
                fade = std::make_shared<glm::vec4>();
            *fade = glm::vec4(data.Fade->Color, std::clamp(data.Fade->Curve.Sample(t).x, 0.f, 1.f));
            layers.erase(std::remove_if(layers.begin(),
                                        layers.end(),
                                        [&](const auto& layer) { return layer.expired() || layer.lock() == fade; }),
                         layers.end());
            layers.emplace_back(fade);
        }
        if (!m_State->LiveAdvance)
            RestoreChildren();
        else if (!m_Root)
        {
            // Unwind ended layers before applying this frame's parent tracks. A continuing
            // layer keeps its actors, simulation and Animator. Cuts are stacked each frame.
            auto unwind = [&](auto&& self, TimelinePlayer& parent, double time) -> void {
                const auto& source = parent.m_Source->GetData();
                for (size_t i = parent.m_Children.size(); i > 0; --i)
                {
                    auto& child = *parent.m_Children[i - 1];
                    if (!child.m_State)
                        continue;
                    const auto& nested = child.m_Source->GetData();
                    auto        local  = source.Subsequences[i - 1].Local(time, nested.Length, source.Length);
                    if (local)
                    {
                        self(self, child, TimelineMap(nested.Warp, *local));
                        child.RestoreCameras();
                    }
                    else
                    {
                        child.RestoreChildren();
                        child.RestoreBoundState();
                    }
                }
            };
            unwind(unwind, *this, t);
        }
        auto* component  = Component();
        if (!component)
            return false;
        using Binding = std::pair<std::string, UUID>;
        auto& bindings = m_State->Bindings;
        bindings.resize(component->Bindings.size());
        std::copy(component->Bindings.begin(), component->Bindings.end(), bindings.begin());
        auto findBinding = [&](const std::string& id) {
            return std::lower_bound(bindings.begin(), bindings.end(), id, [](const Binding& entry, const auto& key) {
                return entry.first < key;
            });
        };
        for (const auto& b : data.Bindings)
            if (b.Kind == TimelineBindingKind::Spawnable)
            {
                const bool exists = TimelineBindingRange(data, b).Contains(t);
                if (exists && !m_Spawned.count(b.ID))
                {
                    auto prefab = Load<PrefabAsset>(m_Scene, b.Prefab);
                    if (m_Scene.GetAssetManager() && !prefab)
                    {
                        Fail("missing spawnable prefab ", b.ID, &b);
                        continue;
                    }
                    if (prefab)
                    {
                        if (std::any_of(prefab->GetEntities().begin(), prefab->GetEntities().end(), [&](auto& node) {
                                return node.Mesh.IsValid() && !Load<MeshAsset>(m_Scene, node.Mesh);
                            }))
                        {
                            Fail("missing spawnable mesh ", b.ID, &b);
                            continue;
                        }
                        auto skeletonID = prefab->GetMeshData().Skeleton;
                        if (skeletonID.IsValid())
                        {
                            auto s = Load<SkeletonAsset>(m_Scene, skeletonID);
                            if (!s)
                            {
                                Fail("missing spawnable skeleton ", b.ID, &b);
                                continue;
                            }
                            Skeletons[skeletonID] = s;
                        }
                    }
                    auto e = m_Scene.InstantiatePrefab(b.Prefab, b.SpawnTransform.Translation);
                    if (b.Particles)
                        e.AddComponent<ParticleSystemComponent>(*b.Particles);
                    if (prefab)
                        e.GetComponent<PrefabInstanceComponent>().Source = prefab;
                    TransformComponent tr;
                    tr.Position = b.SpawnTransform.Translation;
                    tr.Rotation = glm::eulerAngles(b.SpawnTransform.Rotation);
                    tr.Scale    = b.SpawnTransform.Scale;
                    e.SetComponent<TransformComponent>(tr);
                    m_Spawned[b.ID] = e.GetUUID();
                    m_Scene.UpdatePrefabs();
                    CaptureEntity(e.GetUUID());
                }
                else if (!exists && m_Spawned.count(b.ID))
                {
                    auto id = m_Spawned.at(b.ID);
                    if (auto e = m_Scene.GetEntityByUUID(id))
                    {
                        auto erase = [&](auto&& self, Entity node) -> void {
                            for (auto child : m_Scene.GetChildren(node))
                                self(self, child);
                            m_State->Entities.erase(node.GetUUID());
                            m_State->Bases.erase(node.GetUUID());
                        };
                        erase(erase, e);
                        m_Scene.DestroyEntity(e);
                    }
                    m_Spawned.erase(b.ID);
                }
                auto       binding          = findBinding(b.ID);
                const bool existsInBindings = binding != bindings.end() && binding->first == b.ID;
                if (auto spawned = m_Spawned.find(b.ID); spawned != m_Spawned.end())
                {
                    if (existsInBindings)
                        binding->second = spawned->second;
                    else
                        bindings.emplace(binding, b.ID, spawned->second);
                }
                else if (existsInBindings)
                    bindings.erase(binding);
            }
        auto entity = [&](const std::string& b) {
            auto found = findBinding(b);
            return found != bindings.end() && found->first == b ? m_Scene.GetEntityByUUID(found->second) : Entity {};
        };
        for (const auto& b : data.Bindings)
            if (b.Kind == TimelineBindingKind::Possessable)
            {
                auto bound = entity(b.ID);
                if (!bound || !CaptureEntity(bound.GetUUID()))
                {
                    bool reported = false;
                    auto missing  = [&](const auto& track) {
                        reported = true;
                        Fail("unresolved binding ", b.ID, &track);
                    };
                    auto check = [&](const auto& tracks) {
                        for (const auto& tr : tracks)
                            if (tr.Binding == b.ID)
                                missing(tr);
                    };
                    check(data.Properties);
                    check(data.Transforms);
                    check(data.Particles);
                    check(data.Animations);
                    check(data.Activations);
                    check(data.Spaces);
                    for (const auto& tr : data.Patterns)
                        if (std::find(tr.Members.begin(), tr.Members.end(), b.ID) != tr.Members.end())
                            missing(tr);
                    if (!reported)
                        missing(b);
                }
            }
        for (const auto& b : data.Bindings)
            if (auto e = entity(b.ID); e && e.HasComponent<PrefabInstanceComponent>())
            {
                auto& prefab = e.GetComponent<PrefabInstanceComponent>();
                if (prefab.Prefab.IsValid() && !prefab.Expanded && m_Scene.GetAssetManager())
                {
                    auto source = Load<PrefabAsset>(m_Scene, prefab.Prefab);
                    if (!source)
                    {
                        Fail("missing possessable prefab ", b.ID, &b);
                        continue;
                    }
                    if (std::any_of(source->GetEntities().begin(), source->GetEntities().end(), [&](auto& node) {
                            return node.Mesh.IsValid() && !Load<MeshAsset>(m_Scene, node.Mesh);
                        }))
                    {
                        Fail("missing possessable mesh ", b.ID, &b);
                        continue;
                    }
                    auto skeletonID = source->GetMeshData().Skeleton;
                    if (skeletonID.IsValid() && !Load<SkeletonAsset>(m_Scene, skeletonID))
                    {
                        Fail("missing possessable skeleton ", b.ID, &b);
                        continue;
                    }
                    m_State->Entities.at(e.GetUUID()).Expanded = true;
                    e.PatchComponent<PrefabInstanceComponent>([&](auto& c) { c.Source = source; });
                    m_Scene.UpdatePrefabs();
                    for (auto child : m_Scene.GetChildren(e))
                        CaptureEntity(child.GetUUID());
                }
            }
        for (const auto& b : data.Bindings)
            if (auto e = entity(b.ID))
                for (const auto& c : b.ExpectedComponents)
                    if (!TimelineHasComponent(e, c))
                    {
                        Fail("expected component ", c, &b);
                        continue;
                    }
        // Reset before lower tracks so a seek cannot accumulate the previous sample.
        for (auto& track : data.Patterns)
            for (auto& id : track.Members)
                if (auto e = entity(id))
                {
                    auto key   = std::make_pair(e.GetUUID(), std::string_view(track.Path));
                    auto found = m_State->Properties.find(key);
                    if (found != m_State->Properties.end())
                    {
                        auto value = found->second;
                        TimelineProperty(m_Scene, e, track.Path, value, true);
                    }
                    else
                    {
                        glm::vec4 value {};
                        if (TimelineProperty(m_Scene, e, track.Path, value, false))
                            m_State->Properties.emplace(key, value);
                    }
                }
        for (const auto& tr : data.Transforms)
            if (auto e = entity(tr.Binding))
            {
                m_State->Entities.at(e.GetUUID()).Moved = true;
                if (tr.SimulationBake && e.HasComponent<RigidBodyComponent>() &&
                    !m_State->OriginalBodies.count(e.GetUUID()))
                {
                    m_State->OriginalBodies.emplace(e.GetUUID(), e.GetComponent<RigidBodyComponent>().Type);
                    e.PatchComponent<RigidBodyComponent>([](auto& body) { body.Type = RigidBodyType::Kinematic; });
                }
                const auto&        base   = m_State->Entities.at(e.GetUUID()).Transform;
                TransformComponent result = base;
                if (tr.Relative)
                {
                    if (!tr.Position.Keys.empty() || !tr.Rotation.Keys.empty() || !tr.Scale.Keys.empty())
                    {
                        JointTransform delta;
                        delta.Translation = glm::vec3(tr.Position.Sample(t));
                        delta.Rotation    = glm::quat(glm::vec3(tr.Rotation.Sample(t)));
                        delta.Scale       = glm::vec3(tr.Scale.Sample(t, glm::vec4(1)));
                        auto matrix       = base.GetTransform() * delta.Matrix();
                        result.Position   = glm::vec3(matrix[3]);
                        result.Rotation   = glm::eulerAngles(glm::quat(base.Rotation) * delta.Rotation);
                        result.Scale      = base.Scale * delta.Scale;
                        if (std::abs(glm::determinant(matrix)) > std::numeric_limits<float>::epsilon())
                        {
                            auto local      = JointTransform::FromMatrix(matrix);
                            result.Position = local.Translation;
                            result.Rotation = glm::eulerAngles(local.Rotation);
                            result.Scale    = local.Scale;
                        }
                        result.ImportedMatrix   = matrix;
                        result.ImportedPosition = result.Position;
                        result.ImportedRotation = result.Rotation;
                        result.ImportedScale    = result.Scale;
                    }
                }
                else
                {
                    result.Position = glm::vec3(tr.Position.Sample(t, glm::vec4(base.Position, 0)));
                    result.Rotation = glm::vec3(tr.Rotation.Sample(t, glm::vec4(base.Rotation, 0)));
                    result.Scale    = glm::vec3(tr.Scale.Sample(t, glm::vec4(base.Scale, 0)));
                }
                e.SetComponent<TransformComponent>(result);
            }
        // Reconstruct from the captured binding, never from the previous sample.
        for (const auto& track : data.Spaces)
            if (auto e = entity(track.Binding))
            {
                auto& base = m_State->Entities.at(e.GetUUID()).MultiParentConstraint;
                if (!base)
                    continue;
                m_State->Entities.at(e.GetUUID()).Spaced = true;
                auto c = SpaceBase(e, *base);
                for (size_t i = 0; i < track.Keys.size(); ++i)
                {
                    const auto& key = track.Keys[i];
                    if (key.Time > t)
                        break;
                    const auto index = c.FindSource(key.SourceID);
                    if (index == c.Sources.size())
                        continue;
                    // An unresolved key must not interrupt the preceding transition.
                    double sample = t;
                    if (t > key.Time && key.Transition > 0)
                        for (size_t j = i + 1; j < track.Keys.size() && track.Keys[j].Time < t; ++j)
                            if (c.FindSource(track.Keys[j].SourceID) < c.Sources.size())
                            {
                                sample = track.Keys[j].Time;
                                break;
                            }
                    float fraction = key.Transition > 0 && sample < key.Time + key.Transition ?
                                         float((sample - key.Time) / key.Transition) :
                                         1.f;
                    float total    = 0;
                    for (auto& source : c.Sources)
                        total += source.Weight;
                    for (auto& source : c.Sources)
                        source.Weight = total > 0 ? (source.Weight / total) * (1 - fraction) : 0;
                    auto& target = c.Sources[index];
                    target.Weight += fraction;
                    // The target may already be in the old blend with a different offset.
                    const float share = target.Weight > 0 ? fraction / target.Weight : 0;
                    target.Offset = share == 1 ? key.Offset : glm::mix(target.Offset, key.Offset, share);
                    target.Rotation = share == 1 ? key.Rotation : glm::slerp(target.Rotation, key.Rotation, share);
                    if (total == 0)
                        c.Weight *= fraction;
                    else
                        c.Weight = glm::mix(c.Weight, base->Weight, fraction);
                }
                e.SetComponent<MultiParentConstraintComponent>(c);
            }
        for (const auto& tr : data.Activations)
            if (auto e = entity(tr.Binding))
            {
                bool active =
                    std::any_of(tr.Ranges.begin(), tr.Ranges.end(), [&](const auto& r) { return r.Contains(t, m_Source->GetData().Length); });
                m_State->Entities.at(e.GetUUID()).Activated = true;
                m_Scene.SetEntityActive(e, active);
            }
        // Legacy RGB channel tracks decompose radiance into colour and magnitude.
        // Reusing last frame's decomposition accumulates rounding in untouched channels.
        // Only legacy conversions need an emission reset. Modern properties retain
        // independent baselines, including individual colour channels.
        auto lightPath = [](const std::string& path) {
            return path.rfind("Light.", 0) == 0 || path.rfind("PointLight.", 0) == 0 ||
                   path.rfind("DirLight.", 0) == 0 || path.rfind("SpotLight.", 0) == 0 ||
                   path.rfind("AreaLight.", 0) == 0;
        };
        {
            KANS_PROFILE_SCOPE("Evaluate timeline properties");
            for (const auto& tr : data.Properties)
                if (tr.FieldType.empty() &&
                    (tr.Path.rfind("Light.", 0) == 0 || tr.Path.find("_Intensity") != std::string::npos))
                    if (auto e = entity(tr.Binding))
                    {
                        auto& captured = m_State->Entities.at(e.GetUUID());
                        if (tr.Path.rfind("DirLight.", 0) != 0 && e.HasComponent<PointLightComponent>())
                        {
                            if (!captured.Point)
                                captured.Point = e.GetComponent<PointLightComponent>();
                        }
                        else if (tr.Path.rfind("PointLight.", 0) != 0 && e.HasComponent<DirLightComponent>() &&
                                 !captured.Directional)
                            captured.Directional = e.GetComponent<DirLightComponent>();
                        captured.RestoreEmission(e);
                    }
            for (const auto& tr : data.Properties)
                if (lightPath(tr.Path))
                    if (auto e = entity(tr.Binding))
                    {
                        const auto key = std::make_pair(e.GetUUID(), std::string_view(tr.Path));
                        if (!m_State->Properties.count(key))
                        {
                            glm::vec4 base;
                            if (!TimelineProperty(m_Scene, e, tr.Path, base, false))
                            {
                                Fail("unknown property ", tr.Path, &tr);
                                continue;
                            }
                            m_State->Properties.emplace(key, base);
                        }
                    }
            for (const auto& tr : data.Properties)
            {
                if (!tr.FieldType.empty())
                {
                    if (tr.Curve.Keys.empty())
                        continue;
                    auto  target  = entity(tr.Binding);
                    auto& preview = m_Root ? m_Root->PreviewField : PreviewField;
                    if (preview || ScriptEngine::GetSceneContext() != &m_Scene)
                    {
                        if (preview && target)
                            preview(target.GetUUID(), tr, tr.Curve.Sample(t));
                        continue;
                    }
                    auto&          sample = m_State->ScriptSamples[&tr];
                    const uint64_t owner  = target ? uint64_t(target.GetUUID()) : 0;
                    if (sample.Owner != owner)
                    {
                        sample.Release();
                        sample.Owner = owner;
                    }
                    if (!owner)
                        continue;
                    const auto             v = tr.Curve.Sample(t);
                    const Scripting::Value value {v.x, v.y, v.z, v.w};
                    sample.Handle = ScriptEngine::CinematicField(
                        sample.Handle, owner, tr.InstanceID, tr.Path.c_str(), tr.FieldType.c_str(), &value);
                    // A missing script is local to this row, including during a paused seek.
                    if (!sample.Handle && !sample.Missing)
                    {
                        sample.Missing = true;
                        const auto message = "Cannot animate script field " + tr.Path;
                        if (auto& report = m_Root ? m_Root->Diagnostic : Diagnostic)
                            report(message);
                        else if (Log::GetCoreLogger())
                            CORE_WARN("Timeline: {}", message);
                    }
                    else if (sample.Handle)
                        sample.Missing = false;
                    continue;
                }
                if (tr.Binding.empty())
                {
                    if (!m_State->MaterialParameters.count(tr.Path))
                    {
                        Fail("invalid collection property ", tr.Path, &tr);
                        continue;
                    }
                    auto value = tr.UseTimelineTime ? glm::vec4(float(t), 0, 0, 0) :
                                                      tr.Curve.Sample(t, m_State->MaterialParameters.at(tr.Path));
                    if (!TimelineProperty(m_Scene, {}, tr.Path, value, true))
                    {
                        Fail("cannot write property ", tr.Path, &tr);
                        continue;
                    }
                }
                else if (auto e = entity(tr.Binding))
                {
                    if (tr.Path == "Camera.Output")
                    {
                        if (!e.HasComponent<CameraComponent>())
                        {
                            Fail("missing camera for ", tr.Path, &tr);
                            continue;
                        }
                        auto&       output   = e.GetComponent<CameraComponent>().Output;
                        auto        original = m_State->Outputs.try_emplace(e.GetUUID(), output).first;
                        const auto& keys     = tr.Curve.Keys;
                        auto        next =
                            std::upper_bound(keys.begin(), keys.end(), t, [](double time, const TimelineKey& key) {
                                return time < key.Time;
                            });
                        output = next == keys.begin() ? original->second : std::prev(next)->Sprite.value_or(AssetID {});
                        continue;
                    }
                    if (tr.Path == "Sprite.Sprite")
                    {
                        if (!e.HasComponent<SpriteRendererComponent>())
                        {
                            Fail("missing renderer for ", tr.Path, &tr);
                            continue;
                        }
                        auto&       sprite   = e.GetComponent<SpriteRendererComponent>().Sprite;
                        auto        original = m_State->Sprites.try_emplace(e.GetUUID(), sprite).first;
                        const auto& keys     = tr.Curve.Keys;
                        auto        next =
                            std::upper_bound(keys.begin(), keys.end(), t, [](double time, const TimelineKey& key) {
                                return time < key.Time;
                            });
                        sprite = next == keys.begin() ? original->second : std::prev(next)->Sprite.value_or(AssetID {});
                        continue;
                    }
                    const auto key      = std::make_pair(e.GetUUID(), std::string_view(tr.Path));
                    auto       baseline = m_State->Properties.find(key);
                    if (baseline == m_State->Properties.end())
                    {
                        glm::vec4 base;
                        if (!TimelineProperty(m_Scene, e, tr.Path, base, false))
                        {
                            Fail("unknown property ", tr.Path, &tr);
                            continue;
                        }
                        baseline = m_State->Properties.emplace(key, base).first;
                    }
                    auto value = tr.Sample(t, baseline->second);
                    if (!TimelineProperty(m_Scene, e, tr.Path, value, true))
                    {
                        Fail("cannot write property ", tr.Path, &tr);
                        continue;
                    }
                }
            }
        }
        for (auto it = data.Patterns.rbegin(); it != data.Patterns.rend(); ++it)
        {
            auto& track = *it;
            for (auto& clip : track.Clips)
            {
                if (!TimelineRange{clip.Start, clip.End}.Contains(t, data.Length))
                    continue;
                const auto* pattern = &clip.Pattern;
                if (clip.Preset.IsValid())
                {
                    auto& asset = m_Root ? m_Root->Timelines[clip.Preset] : Timelines[clip.Preset];
                    if (!asset)
                        asset = Load<TimelineAsset>(m_Scene, clip.Preset);
                    if (!asset || !asset->GetData().PatternPreset)
                    {
                        Fail("missing pattern preset ", track.Path, &track);
                        continue;
                    }
                    pattern = &*asset->GetData().PatternPreset;
                }
                const auto& phases = m_Phases[{pattern, track.Members.size()}].Get(*pattern, track.Members.size());
                for (size_t i = 0; i < track.Members.size(); ++i)
                    if (auto e = entity(track.Members[i]))
                    {
                        glm::vec4 value {};
                        if (!TimelineProperty(m_Scene, e, track.Path, value, false))
                        {
                            Fail("unknown pattern property ", track.Path, &track);
                            continue;
                        }
                        value = clip.Apply(*pattern, data.Tempo, t, phases[i], value, data.Length);
                        if (!TimelineProperty(m_Scene, e, track.Path, value, true))
                            Fail("cannot write pattern property ", track.Path, &track);
                    }
            }
        }
        m_State->EvaluatedAnimators.clear();
        {
            KANS_PROFILE_SCOPE("Evaluate timeline animations");
            for (const auto& tr : data.Animations)
                if (auto e = entity(tr.Binding))
                {
                    if (tr.Sprites)
                    {
                        if (!e.HasComponent<SpriteAnimatorComponent>())
                        {
                            Fail("missing sprite animator ", tr.Binding, &tr);
                            continue;
                        }
                        auto& animator              = e.GetComponent<SpriteAnimatorComponent>();
                        auto& state                 = m_State->Entities.at(e.GetUUID());
                        state.SpriteAnimationActive = true;
                        animator.TimelineSprite     = {};
                        for (const auto& section : tr.Clips)
                        {
                            if (!TimelineRange {section.Start, section.End}.Contains(t, data.Length))
                                continue;
                            SpriteClock clock;
                            clock.Library = animator.Asset == section.Clip && animator.Player ?
                                                animator.Player->Library :
                                                Load<SpriteAnimation>(m_Scene, section.Clip);
                            if (!clock.Play(section.Movement))
                            {
                                Fail("missing sprite animation ", section.Movement, &section);
                                continue;
                            }
                            auto mode = section.Loop ? SpriteLoop::Loop : SpriteLoop::Once;
                            clock.Step(section.ClipIn, {}, mode);
                            clock.Step((t - section.Start) * section.Speed, {}, mode);
                            animator.TimelineMovement = clock.Clip->Name;
                            animator.TimelineFrame    = clock.Frame;
                            animator.TimelineSprite   = clock.Display;
                        }
                        continue;
                    }
                    m_State->Entities.at(e.GetUUID()).Posed = true;
                    EvaluateAnimation(tr, e.GetUUID(), t);
                    auto markJoints = [&](const auto& joints) {
                        for (auto joint : joints)
                            if (auto found = m_State->Entities.find(joint); found != m_State->Entities.end())
                                found->second.Moved = true;
                    };
                    if (e.HasComponent<AnimatorComponent>())
                        markJoints(e.GetComponent<AnimatorComponent>().JointEntities);
                    else if (e.HasComponent<ModelPoseComponent>())
                        markJoints(e.GetComponent<ModelPoseComponent>().JointEntities);
                }
        }
        if (!m_Scene.m_DeferIK)
        {
            bool           models = false;
            std::vector<UUID> refreshed;
            for (const auto& track : data.Properties)
                if (track.Path.rfind("IK.", 0) == 0)
                    if (auto e = entity(track.Binding); e && !m_State->EvaluatedAnimators.count(e.GetUUID()))
                    {
                        const auto id = e.GetUUID();
                        if (std::find(refreshed.begin(), refreshed.end(), id) != refreshed.end())
                            continue;
                        refreshed.push_back(id);
                        if (e.HasComponent<AnimatorComponent>() && m_Scene.PrepareAnimator(e))
                            m_Scene.ApplyAnimatorPose(e, e.GetComponent<AnimatorComponent>().Player->GetPose());
                        else
                            models = true;
                    }
            if (models)
                m_Scene.UpdateModelPoses();
        }
        for (const auto& tr : data.Particles)
            if (auto e = entity(tr.Binding))
                EvaluateParticles(tr, e.GetUUID(), t);
        RestoreCameras();
        for (const auto& cut : data.CameraCuts)
            if (TimelineRange {cut.Start, cut.End}.Contains(t, m_Source->GetData().Length))
            {
                auto target = entity(cut.Binding);
                if (!target || !target.HasComponent<CameraComponent>())
                {
                    Fail("camera cut target is not a camera ", cut.Binding, &cut);
                    continue;
                }
                for (auto handle : m_Scene.m_Registry.view<CameraComponent, IDComponent>())
                {
                    Entity camera {handle, &m_Scene};
                    auto&  primary = camera.GetComponent<CameraComponent>().Primary;
                    m_State->Cameras.emplace(camera.GetUUID(), primary);
                    primary = camera == target;
                }
            }
        // Children take precedence over parent cuts while their shot is active.
        for (size_t i = 0; i < m_Children.size(); ++i)
        {
            auto& child   = *m_Children[i];
            auto& section = data.Subsequences[i];
            auto& map     = child.m_Local->Bindings;
            map           = component->Bindings;
            for (auto& [key, id] : m_Spawned)
                map[key] = id;
            auto local = section.Local(t, child.m_Source->GetData().Length, m_Source->GetData().Length);
            for (auto& [key, host] : section.Bindings)
            {
                if (auto found = m_Spawned.find(host); found != m_Spawned.end())
                    map[key] = found->second;
                else if (auto entry = component->Bindings.find(host); entry != component->Bindings.end())
                    map[key] = entry->second;
                else if (local)
                {
                    Fail("unresolved host binding ", host, &section);
                    local.reset();
                    break;
                }
            }
            for (auto& [key, id] : section.Entities)
                map[key] = id;
            if (local)
            {
                if (!child.Evaluate(*local))
                    Fail(child.Error() ? child.Error()->Message : "subsequence evaluation failed", {}, &section);
                m_WaitingForAssets |= child.WaitingForAssets();
            }
        }
        if (inputScene != &m_Scene)
            for (const auto& binding : data.Bindings)
            {
                auto target = entity(binding.ID);
                if (!target || !target.HasComponent<ClothComponent>())
                    continue;
                if (target.HasComponent<GeometryCacheComponent>())
                {
                    const auto& geometry = target.GetComponent<GeometryCacheComponent>();
                    if (geometry.Product || geometry.Asset.IsValid())
                        continue;
                }
                auto& cloth = target.GetComponent<ClothComponent>();
                if (cloth.Enabled && (!cloth.Runtime || !cloth.Runtime->BindingValid) && cloth.Asset.IsValid())
                    if (auto source = Load<ClothAsset>(m_Scene, cloth.Asset))
                        m_Scene.BindCloth(target, source);
                auto r = cloth.Runtime;
                if (!cloth.Enabled || !r || !r->BindingValid || !r->Stream)
                    continue;
                auto& sim = m_State->Simulations[target.GetUUID()];
                if (!sim)
                {
                    sim           = CreateRef<ClothPlayback>(*r, cloth, data.FrameRate);
                    sim->Interval = data.SnapshotInterval;
                    sim->Budget   = data.ReplayBudget;
                    try
                    {
                        sim->BindInputs(m_Scene, target.GetUUID(), data, *component, this);
                    }
                    catch (const std::exception& ex)
                    {
                        sim.reset();
                        Fail(ex.what(), {}, &cloth);
                        continue;
                    }
                }
                const double frame = std::floor(t * data.FrameRate + 1e-7);
                try
                {
                    if (frame > UINT32_MAX || !sim->Seek(uint32_t(frame)))
                    {
                        Fail("Cloth replay budget exceeded. Bake simulation or seek closer.", {}, &cloth);
                        continue;
                    }
                }
                catch (const std::exception& ex)
                {
                    Fail(ex.what(), {}, &cloth);
                    continue;
                }
                *r                = sim->Current;
                r->TimelineDriven = true;
                r->Active         = true;
                m_Scene.DirtySubtree(target);
            }
        for (const auto& binding : data.Bindings)
            if (auto target = entity(binding.ID); target && target.HasComponent<GeometryCacheComponent>())
            {
                auto& c = target.GetComponent<GeometryCacheComponent>();
                if (!c.Timeline)
                    continue;
                m_State->Entities.at(target.GetUUID()).Geometry = true;
                if (!c.Runtime)
                    c.Runtime = CreateRef<GeometryPlayback>();
                GeometrySettings settings = c;
                if (c.Asset.IsValid())
                    settings.Product = Load<GeometryCache>(m_Scene, c.Asset);
                for (const auto& section : data.Geometry)
                    if (section.Binding == binding.ID)
                    {
                        settings.Start  = section.Start;
                        settings.End    = section.End;
                        settings.Offset = section.Offset;
                        settings.Rate   = section.Rate;
                        settings.Loop   = section.Loop;
                    }
                c.Runtime->Update(settings, m_Scene.ResolveMesh(target), t);
                m_Scene.DirtySubtree(target);
            }
        if (!m_Scene.m_DeferIK && (!m_State->LiveAdvance || !data.Spaces.empty()))
            m_Scene.UpdateTransformConstraints(0);
        m_Scene.UpdateBounds();
        for (auto it = m_Failures.begin(); it != m_Failures.end();)
            if (!it->second.Seen)
                it = m_Failures.erase(it);
            else
                ++it;
        return m_Playing || !m_Error;
    }
    bool TimelinePlayer::Play()
    {
        if (m_Playing)
            return true;
        if (m_Completed)
        {
            RestoreBoundState();
            m_Time = 0;
            m_Fired.clear();
        }
        if (!CaptureBoundState())
            return false;
        m_Playing = true;
        if (!m_Entered && !Evaluate(m_Time))
        {
            m_Playing = false;
            return false;
        }
        m_Completed = false;
        UpdateAudio(true);
        if (!m_Entered)
        {
            m_Entered = true;
            CrossEvents(m_Time == 0 ? -1 : m_Time, m_Time, m_Time == 0);
        }
        if (m_Source->GetData().Length == 0)
            Finish();
        return true;
    }
    void TimelinePlayer::Pause()
    {
        m_Playing = false;
        for (auto& child : m_Children)
            child->Pause();
        if (m_Audio)
            m_Audio->Pause();
    }

    AudioVoiceHandle TimelinePlayer::GetAudioVoice(size_t track) const
    {
        return m_Audio ? m_Audio->GetTrackVoice(track) : AudioVoiceHandle {};
    }

    TimelineAudioStats TimelinePlayer::GetAudioStats() const
    {
        auto stats = m_Audio ? m_Audio->GetStats() : TimelineAudioStats {};
        for (auto& child : m_Children)
        {
            auto nested = child->GetAudioStats();
            stats.ActiveVoices += nested.ActiveVoices;
            if (std::abs(nested.DriftSeconds) > std::abs(stats.DriftSeconds))
                stats.DriftSeconds = nested.DriftSeconds;
        }
        return stats;
    }

    void TimelinePlayer::UpdateAudio(bool seek)
    {
        auto* engine    = m_Scene.GetAudioEngine();
        auto* component = Component();
        if (!engine || !component || m_Scene.m_AudioPaused)
            return;
        auto&  data = m_Source->GetData();
        double slope;
        double time  = std::clamp(TimelineMap(data.Warp, m_Time, &slope), 0., data.Length);
        double speed = component->Speed * slope;
        for (size_t i = 0; i < m_Children.size(); ++i)
        {
            auto& child   = *m_Children[i];
            auto& section = data.Subsequences[i];
            auto  local   = section.Local(time, child.m_Source->GetData().Length, m_Source->GetData().Length);
            if (!local || time >= section.End ||
                (section.Loops &&
                 section.Elapsed(time) >=
                     section.Loops *
                         ((section.TrimOut ? section.TrimOut : child.m_Source->GetData().Length) - section.TrimIn)))
            {
                child.Pause();
                continue;
            }
            double factor;
            TimelineMap(section.Warp, time - section.Start, &factor);
            child.m_Local->Speed = speed * section.Rate * factor;
            bool restart         = seek || !child.m_Playing || *local < child.m_Time;
            child.m_Time         = *local;
            child.m_Playing      = m_Playing;
            child.UpdateAudio(restart);
        }
        if (speed <= 0)
        {
            m_Audio.reset();
            return;
        }
        if (data.Audio.empty())
            return;
        if (!m_Playing)
        {
            if (seek && m_Audio)
                m_Audio->Scrub(time);
            return;
        }
        if (!m_Audio)
        {
            m_Audio = std::make_unique<TimelineAudioPlayer>(
                *engine,
                m_Source,
                [this](AssetID id) -> Ref<const AudioClipAsset> {
                    if (auto it = AudioClips.find(id); it != AudioClips.end())
                        return it->second;
                    if (auto* assets = m_Scene.GetAssetManager())
                    {
                        auto clip = assets->Request<AudioClipAsset>(id);
                        if (clip.IsReady())
                            return clip.Asset;
                    }
                    return {};
                },
                [this](const std::string& binding) -> std::optional<AudioSpatialParams> {
                    UUID id = 0;
                    if (auto spawned = m_Spawned.find(binding); spawned != m_Spawned.end())
                        id = spawned->second;
                    else if (const auto* c = Component())
                        if (auto bound = c->Bindings.find(binding); bound != c->Bindings.end())
                            id = bound->second;
                    const auto entity = m_Scene.GetEntityByUUID(id);
                    if (!entity || !m_Scene.IsEntityActive(entity))
                        return std::nullopt;
                    auto spatial          = m_Scene.GetAudioSpatialParams(entity);
                    spatial.DopplerFactor = 0;
                    return spatial;
                },
                m_Owner);
            seek = true;
        }
        const auto master = component->ClockSource == TimelineClockSource::Audio ?
                                std::optional<size_t>(component->AudioClockTrack) :
                                std::nullopt;
        if (seek)
            m_Audio->Play(time, speed, component->AudioOffset, master);
        else
            m_Audio->Update(time, speed, component->AudioOffset, master);
    }
    void TimelinePlayer::Stop()
    {
        if (Component() && Component()->WrapMode == TimelineWrapMode::Reset)
            RestoreChildren();
        else
            for (auto& child : m_Children)
                child->Stop();
        m_Children.clear();
        m_Audio.reset();
        m_Playing = false;
        auto c    = Component();
        if (c && c->WrapMode == TimelineWrapMode::Reset)
            RestoreBoundState();
        else
        {
            RestoreCameras();
            RemoveSpawned();
            if (m_State)
            {
                m_State->ReleaseSimulation(m_Scene);
                m_State->ReleaseParticles(m_Scene);
                m_State->ReleaseSlots(m_Scene);
            }
            m_State.reset();
        }
        m_Failures.clear();
        m_Time      = 0;
        m_Completed = false;
        m_Entered   = false;
        m_Fired.clear();
    }
    void TimelinePlayer::CrossEvents(double from, double to, bool includeZero)
    {
        if (to < from || !m_State)
            return;
        struct Crossing
        {
            double        Time;
            TimelineEvent Event;
            UUID                       Target;
            std::optional<SpriteClock> Sprite;
            const SpriteCue*           Cue = nullptr;
        };
        // Warps are validated monotone. Find the first input that reaches a marker,
        // including a marker on a plateau. Straight sections need no inversion.
        auto inverse = [](const TimelineCurve& warp, double value, double end) {
            if (warp.Keys.empty())
                return value;
            double left = 0, right = end;
            if (value <= TimelineMap(warp, left))
                return left;
            for (;;)
            {
                double middle = left + (right - left) / 2;
                if (middle == left || middle == right)
                    return right;
                if (TimelineMap(warp, middle) < value)
                    left = middle;
                else
                    right = middle;
            }
        };
        std::vector<Crossing>    pending;
        TimelineBoundState::Pass path;
        auto collect = [&](auto&& self, TimelinePlayer& player, double begin, double end, bool entering) -> void {
            const auto& data   = player.m_Source->GetData();
            double      first  = begin < 0 ? -1 : TimelineMap(data.Warp, begin);
            double      last   = std::clamp(TimelineMap(data.Warp, end), 0., data.Length);
            size_t      offset = pending.size();
            if (ScriptEngine::GetSceneContext() == &m_Scene)
                for (const auto& track : data.Animations)
                    if (track.Sprites)
                    {
                        UUID target = 0;
                        if (auto component = player.Component())
                            if (auto it = component->Bindings.find(track.Binding); it != component->Bindings.end())
                                target = it->second;
                        if (auto it = player.m_Spawned.find(track.Binding); it != player.m_Spawned.end())
                            target = it->second;
                        for (const auto& section : track.Clips)
                        {
                            if (first >= section.End || last < section.Start)
                                continue;
                            SpriteClock clock;
                            auto        actor = m_Scene.GetEntityByUUID(target);
                            if (!actor || !actor.HasComponent<SpriteAnimatorComponent>() ||
                                !m_Scene.IsEntityActive(actor))
                                continue;
                            const auto& animator = actor.GetComponent<SpriteAnimatorComponent>();
                            clock.Library        = animator.Asset == section.Clip && animator.Player ?
                                                       animator.Player->Library :
                                                       Load<SpriteAnimation>(m_Scene, section.Clip);
                            if (!clock.Play(section.Movement))
                                continue;
                            auto   mode  = section.Loop ? SpriteLoop::Loop : SpriteLoop::Once;
                            double start = std::max(first, section.Start);
                            clock.Step(section.ClipIn, {}, mode);
                            clock.Step((start - section.Start) * section.Speed, {}, mode);
                            clock.Entered = first >= section.Start && !entering;
                            auto notify   = [&](const SpriteCue* cue) {
                                double time = start + (section.Speed ? clock.StepTime / std::abs(section.Speed) : 0);
                                pending.push_back({time, {}, target, clock, cue});
                                return true;
                            };
                            double duration = (std::min(last, section.End) - start) * section.Speed;
                            if (duration != 0)
                                clock.Step(duration, std::ref(notify), mode);
                            else if (!clock.Entered)
                                for (const auto& cue : clock.Clip->Frames[clock.Frame].Events)
                                    if (!notify(&cue))
                                        break;
                        }
                    }

            for (size_t i = 0; i < data.Events.size(); ++i)
            {
                const auto& event = data.Events[i];
                if (event.Time > last || event.Time < first || (event.Time == first && !entering))
                    continue;
                if (path.empty() ? !m_Fired.insert(i).second : !m_State->NestedEvents.emplace(path, i).second)
                    continue;
                UUID target = 0;
                if (auto component = player.Component())
                    if (auto found = component->Bindings.find(event.Binding); found != component->Bindings.end())
                        target = found->second;
                if (auto found = player.m_Spawned.find(event.Binding); found != player.m_Spawned.end())
                    target = found->second;
                pending.push_back({event.Time, event, target});
            }
            for (size_t i = 0; i < player.m_Children.size(); ++i)
            {
                auto& section = data.Subsequences[i];
                if (last < section.Start || first >= section.End || (first == last && !entering))
                    continue;
                auto&  child = *player.m_Children[i];
                double span  = (section.TrimOut ? section.TrimOut : child.m_Source->GetData().Length) - section.TrimIn;
                double a = section.Elapsed(first), b = section.Elapsed(last);
                for (double pass = std::floor(a / span); !section.Loops || pass < section.Loops; ++pass)
                {
                    double start = pass * span;
                    bool   entry = first < section.Start || start > a || (entering && first == section.Start);
                    path.emplace_back(i, pass);
                    size_t base = pending.size();
                    self(self,
                         child,
                         section.TrimIn + std::max(0., a - start),
                         section.TrimIn + std::min(span, b - start),
                         entry);
                    path.pop_back();
                    for (size_t j = base; j < pending.size(); ++j)
                    {
                        double elapsed  = (start + (pending[j].Time - section.TrimIn)) / section.Rate;
                        pending[j].Time = section.Start + inverse(section.Warp, elapsed, section.End - section.Start);
                    }
                    double next = (pass + 1) * span;
                    if (next > b || (next == b && last >= section.End) || next <= start)
                        break;
                }
            }
            if (!path.empty())
                for (size_t j = offset; j < pending.size(); ++j)
                    pending[j].Time = inverse(data.Warp, pending[j].Time, data.Length);
        };
        collect(collect, *this, from, to, includeZero);
        std::stable_sort(
            pending.begin(), pending.end(), [](const Crossing& a, const Crossing& b) { return a.Time < b.Time; });
        // Callbacks may stop the player and destroy the entire child tree.
        for (const auto& crossing : pending)
        {
            if (crossing.Sprite)
            {
                if (ScriptEngine::GetSceneContext() == &m_Scene && !m_Scene.PendingDestroy(crossing.Target))
                    ScriptTimeline::QueueSprite(m_Owner, crossing.Target, *crossing.Sprite, crossing.Cue);
                continue;
            }
            auto sinks = m_Events;
            for (const auto& [id, sink] : sinks)
                if (m_Events.count(id) && sink)
                {
                    sink(crossing.Event);
                    if (!m_Playing)
                        return;
                }
            if (!m_Playing)
                return;
            if (ScriptEngine::GetSceneContext() == &m_Scene)
                ScriptTimeline::Queue(m_Owner, crossing.Target, crossing.Event, false);
        }
    }
    bool TimelinePlayer::Seek(double time)
    {
        if (!std::isfinite(time) || !m_Source)
            return false;
        if (m_Completed)
        {
            RestoreBoundState();
            m_Completed = false;
            m_Fired.clear();
        }
        double to = std::clamp(time, 0.0, m_Source->GetData().Length), from = m_Time;
        if (!Evaluate(to))
            return false;
        m_Time = to;
        if (const auto* c = Component(); c && c->ClockSource == TimelineClockSource::MusicSet)
            if (auto* music = m_Scene.GetMusicSetPlayer(m_Scene.GetEntityByUUID(m_Owner)))
                if (music->SeekSeconds(std::max(0.0, to - c->AudioOffset)))
                    m_State->MusicClock = to;
        UpdateAudio(true);
        // Per pass dedup survives backward seeks: rewinding alone does not rearm a marker.
        if (m_Playing && to > from)
            CrossEvents(from, to);
        if (m_Playing && to == m_Source->GetData().Length && !(Component() && Component()->Loop))
            Finish();
        return true;
    }
    void TimelinePlayer::Finish()
    {
        if (m_Completed)
            return;
        const double end   = m_Time;
        auto         fired = std::move(m_Fired);
        if (Component() && Component()->WrapMode == TimelineWrapMode::Hold)
        {
            // Keep the sampled slots and the original baseline for replay. Unwind cuts in reverse order.
            auto hold = [](auto&& self, TimelinePlayer& player) -> void {
                for (auto it = player.m_Children.rbegin(); it != player.m_Children.rend(); ++it)
                    self(self, **it);
                player.m_Playing = false;
                player.m_Audio.reset();
                player.RestoreCameras();
                if (player.m_State)
                {
                    player.m_State->ReleaseSprites(player.m_Scene);
                    player.m_State->ReleaseSimulation(player.m_Scene);
                    player.m_State->ReleaseParticles(player.m_Scene);
                    player.m_State->Particles.clear();
                }
                player.RemoveSpawned();
            };
            hold(hold, *this);
        }
        else
            Stop();
        m_Fired     = std::move(fired);
        m_Time      = end;
        m_Completed = true;
        if (ScriptEngine::GetSceneContext() == &m_Scene)
            ScriptTimeline::Queue(m_Owner, 0, {}, true);
        auto sinks = m_Finished;
        for (const auto& [id, sink] : sinks)
            if (m_Finished.count(id) && sink)
                sink();
    }
    void TimelinePlayer::Advance(double seconds)
    {
        auto c = Component();
        if (!m_Playing || !c || !std::isfinite(seconds) || seconds < 0 || !std::isfinite(c->Speed) || c->Speed < 0)
            return;
        double remaining = seconds * c->Speed, length = m_Source->GetData().Length;
        if (!std::isfinite(remaining))
            return;
        if (length == 0)
        {
            Finish();
            return;
        }
        const auto evaluate = [&](double time) {
            if (m_State)
                m_State->LiveAdvance = true;
            const bool evaluated = Evaluate(time);
            if (m_State)
                m_State->LiveAdvance = false;
            if (!evaluated)
            {
                m_Playing = false;
                m_Audio.reset();
            }
            return evaluated;
        };

        std::optional<double> clock;
        if (c->Speed > 0)
        {
            if (m_Source->GetData().Warp.Keys.empty() && m_Audio && !m_Scene.m_AudioPaused &&
                c->ClockSource == TimelineClockSource::Audio)
                clock = m_Audio->GetClockTime(c->AudioClockTrack);
            else if (c->ClockSource == TimelineClockSource::MusicSet)
                if (const auto* music = m_Scene.GetMusicSetPlayer(m_Scene.GetEntityByUUID(m_Owner)))
                    if (auto position = music->GetPosition())
                    {
                        const double target = std::max(0., position->Seconds + c->AudioOffset);
                        if (c->Loop && m_State)
                        {
                            auto& previous = m_State->MusicClock;
                            if (previous && target < *previous)
                            {
                                previous = target;
                                m_Time   = std::fmod(target, length);
                                if (evaluate(m_Time))
                                    UpdateAudio(true);
                                return;
                            }
                            remaining = target - previous.value_or(m_Time);
                            previous  = target;
                        }
                        else
                            clock = target;
                    }
        }
        if (clock)
        {
            const auto target = std::clamp(*clock, 0.0, length);
            if (target < m_Time)
            {
                m_Time = target;
                if (evaluate(m_Time))
                    UpdateAudio();
                return;
            }
            remaining = target - m_Time;
        }
        bool wrapped = false;
        while (m_Playing && remaining > 0)
        {
            // The zero step at the exact end must wrap before reducing the advance.
            if (m_Time != length && remaining - length == remaining && Component() && Component()->Loop)
            {
                // Collapse whole passes whose duration is below the precision of the advance.
                // The current pass is a new one, so its markers are armed again as after a wrap.
                wrapped   = true;
                remaining = std::fmod(remaining, length);
                m_Fired.clear();
                m_State->NestedEvents.clear();
                if (remaining == 0)
                    break;
            }
            double step = (std::min)(remaining, length - m_Time), from = m_Time;
            m_Time += step;
            remaining -= step;
            // Scene advances the live Animator before timelines. Preserve script parameters,
            // state transitions and action clocks during playback; explicit Evaluate/Seek samples
            // the captured baseline for deterministic scrubbing instead.
            if (!evaluate(m_Time))
                return;
            CrossEvents(from, m_Time);
            if (!m_Playing)
                return;
            if (m_Time == length)
            {
                if (!(Component() && Component()->Loop))
                {
                    Finish();
                    return;
                }
                m_Time = 0;
                m_Fired.clear();
                m_State->NestedEvents.clear();
                if (!evaluate(0))
                    return;
                wrapped = true;
                CrossEvents(-1, 0, true);
            }
        }
        if (m_Playing)
            UpdateAudio(wrapped);
    }
} // namespace Kans
