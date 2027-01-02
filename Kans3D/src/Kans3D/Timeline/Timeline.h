#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <set>
#include "TimelineCurve.h"
#include "Kans3D/Animation/Animation.h"
#include "Kans3D/Audio/AudioEngine.h"
#include "Kans3D/Core/UUID.h"
#include "Kans3D/VFX/ParticleSystemComponent.h"

namespace Kans
{
    class VfxSystemAsset;
    struct TimelineRange
    {
        double Start = 0, End = 0;
        bool Contains(double t, double length = -1) const
        {
            return t >= Start && (t < End || (t == End && End == length));
        }
    };
    enum class TimelineBindingKind : uint8_t
    {
        Possessable,
        Spawnable
    };
    struct TimelineBinding
    {
        std::string              ID, Name;
        TimelineBindingKind      Kind = TimelineBindingKind::Possessable;
        AssetID                  Prefab, Skeleton; // Skeleton is optional for plain clip evaluation without Animator.
        JointTransform           SpawnTransform;
        TimelineRange            Lifetime {-1, 0}; // Start=-1 derives first track start; End=0 means timeline length.
        std::vector<std::string> ExpectedComponents;
        // Spawnable root component, since model prefabs contain geometry rather than VFX components.
        std::optional<ParticleSystemComponent> Particles;
    };
    struct TimelineTransformTrack
    {
        std::string   Binding;
        bool          Relative = true;
        TimelineCurve Position, Rotation, Scale; // Rotation: Euler radians.
        bool SimulationBake = false;
    };
    struct TimelinePropertyTrack
    {
        std::string   Binding, Path;
        TimelineCurve Curve;
        bool          IsDiscrete() const
        {
            return IsLayerMask() || Path == "Transform.SortingLayer" || Path == "Transform.SortingOrder" ||
                   Path == "Transform.MaskInteraction" || Path == "Line.SortingLayer" || Path == "Line.SortingOrder" ||
                   Path == "Line.MaskInteraction" || Path == "Trail.SortingLayer" || Path == "Trail.SortingOrder" ||
                   Path == "Trail.MaskInteraction";
        }
        bool          IsLayerMask() const
        {
            return Path.size() >= 13 && Path.compare(Path.size() - 13, 13, ".RenderLayers") == 0;
        }
        KANS_API glm::vec4 Sample(double time, glm::vec4 fallback = {}) const;
        bool          UseTimelineTime = false;
        std::string   FieldType;
        uint64_t      InstanceID = 0;
    };
    struct SpaceSwitchKey
    {
        double    Time   = 0;
        UUID      SourceID = 0;
        glm::vec3 Offset {0};
        glm::quat Rotation {1, 0, 0, 0};
        double    Transition = 0;
    };
    struct SpaceSwitchTrack
    {
        std::string                 Binding;
        std::vector<SpaceSwitchKey> Keys;
    };
    struct TimelineActivationTrack
    {
        std::string                Binding;
        std::vector<TimelineRange> Ranges;
    };
    struct TimelineAnimationSection
    {
        AssetID Clip;
        double  Start = 0, End = 0, ClipIn = 0, ClipOut = 0, Speed = 1, BlendIn = 0, BlendOut = 0;
        std::vector<AvatarMaskEntry> Mask;
        std::vector<std::string> Properties;
        float Weight = 1;
        bool Additive = false;
        double ReferenceTime = 0;
        AssetID RetargetProfile;
        std::string                  Movement;
        bool                         Loop = false;
        bool Partial() const { return Additive || !Mask.empty() || !Properties.empty(); }
        // ClipOut=0 uses source duration; timeline End is explicit. Trim is clamped, never loops.
    };
    struct TimelineAnimationTrack
    {
        std::string                           Binding, Slot; // Empty: "Timeline" if present, otherwise first AN4 slot.
        std::vector<TimelineAnimationSection> Clips;
        bool                                  Sprites = false;
    };
    enum class TimelineParticleOnEnd : uint8_t
    {
        Finish,
        Kill
    };
    struct TimelineParticleSection
    {
        double                Start = 0, End = 0;
        TimelineParticleOnEnd OnEnd = TimelineParticleOnEnd::Finish;
    };
    struct TimelineParticleParameter
    {
        std::string   Name;
        Vfx::Type     Type = Vfx::Type::Float;
        TimelineCurve Curve;
    };
    struct TimelineParticleTrack
    {
        std::string                            Binding;
        bool                                   DesiredAge        = false;
        float                                  FixedTick         = 1.f / 60;
        double                                 MaxSimulationTime = 10;
        std::vector<TimelineParticleSection>   Sections;
        std::vector<TimelineParticleParameter> Parameters;
    };
    struct TimelineEvent
    {
        double      Time = 0;
        std::string Name, Payload, Binding, Method; // Method(string payload), optional bound script call.
    };
    struct TimelineCameraCut
    {
        double      Start = 0, End = 0;
        std::string Binding;
    };
    struct TimelineAudioFade
    {
        double         Length = 0;
        AudioFadeCurve Curve  = AudioFadeCurve::Linear;
    };
    struct TimelineAudioClip
    {
        AssetID           Clip;
        double            Start = 0, End = 0, ClipIn = 0;
        float             VolumeDb = 0;
        TimelineAudioFade FadeIn, FadeOut;
        bool PitchFollowsRate = true;
    };
    struct TimelineAudioTrack
    {
        std::string                    Bus  = "Music", Binding;
        bool                           Mute = false;
        std::vector<TimelineAudioClip> Clips;
    };
    struct TimelineSubsequence
    {
        AssetID Child;
        double Start=0, End=0, TrimIn=0, TrimOut=0, Rate=1;
        unsigned Loops=1; // Zero repeats through End.
        bool Hold=false;
        TimelineCurve Warp;
        std::map<std::string,std::string> Bindings;
        std::map<std::string,UUID> Entities;
        // Zero preserves the original layout, one row per section.
        uint64_t Row = 0;
        KANS_API double Elapsed(double) const;
        KANS_API std::optional<double> Local(double time, double length, double parentLength = -1) const;
    };
    KANS_API double TimelineMap(const TimelineCurve&, double, double* rate = nullptr);
    struct TimelineGeometrySection
    {
        std::string Binding;
        double Start=0, End=1, Offset=0, Rate=1;
        bool Loop=false;
    };
    struct TempoMarker
    {
        double Time = 0, BPM = 120;
        int BeatsPerBar = 4;
    };
    using TempoMap = std::vector<TempoMarker>;
    struct BeatPosition
    {
        int64_t Bar = 1;
        int Beat = 1;
        double Fraction = 0;
    };
    // Each marker starts a new bar. The first meter extends backwards.
    KANS_API std::optional<BeatPosition> TimelineBeat(const TempoMap&, double time);
    std::optional<double> TimelineSeconds(const TempoMap&, BeatPosition);
    // Zero divisions means whole bars.
    KANS_API double SnapBeat(const TempoMap&, double time, int divisions);
    KANS_API        std::vector<double>
                    TimelineGrid(const TempoMap&, double from, double to, int divisions, double spacing = 0);

    enum class PatternOrder : uint8_t { Forward, Reverse, FromCentre, ToCentre, Alternating, Random };
    enum class PatternCombine : uint8_t { Replace, Multiply, Add };
    struct TimelinePattern
    {
        TimelineCurve Curve; // Normalized phase in [0,1].
        double Period = 1, Spread = 1;
        PatternOrder Order = PatternOrder::Forward;
        unsigned GroupSize = 1, Seed = 1;
        PatternCombine Combine = PatternCombine::Replace;
        KANS_API double Phase(size_t member, size_t count) const;
    };
    struct TimelinePhaseCache
    {
        KANS_API const std::vector<double>& Get(const TimelinePattern&, size_t count);

    private:
        std::vector<double> m_Phases;
        unsigned m_Group = 0, m_Seed = 0;
        double m_Spread = 0;
        PatternOrder m_Order = PatternOrder::Forward;
    };
    struct TimelinePatternClip
    {
        double Start = 0, End = 1, BlendIn = 0, BlendOut = 0;
        float Weight = 1;
        double PeriodScale = 1, PhaseOffset = 0;
        TimelinePattern Pattern;
        AssetID Preset;
        KANS_API glm::vec4 Apply(const TimelinePattern&,
                                 const TempoMap&,
                                 double    time,
                                 double    delay,
                                 glm::vec4 base,
                                 double    length = -1) const;
    };
    struct TimelinePatternTrack
    {
        std::vector<std::string> Members;
        std::string Path;
        std::vector<TimelinePatternClip> Clips;
    };
    struct TimelineFadeTrack
    {
        glm::vec3     Color {0};
        TimelineCurve Curve;
    };
    struct TimelineData
    {
        double                               Length = 0, FrameRate = 30;
        std::vector<TimelineBinding>         Bindings;
        std::vector<SpaceSwitchTrack>        Spaces;
        std::vector<TimelineTransformTrack>  Transforms;
        std::vector<TimelinePropertyTrack>   Properties;
        std::vector<TimelineActivationTrack> Activations;
        std::vector<TimelineAnimationTrack>  Animations;
        std::vector<TimelineParticleTrack>   Particles;
        std::vector<TimelineEvent>           Events;
        std::vector<TimelineCameraCut>       CameraCuts;
        std::vector<TimelineAudioTrack>      Audio;
        TimelineCurve Warp;
        std::vector<TimelineSubsequence> Subsequences;
        std::vector<TimelineGeometrySection> Geometry;
        uint32_t SnapshotInterval = 15, ReplayBudget = 120;
        TempoMap Tempo;
        std::optional<TimelinePattern> PatternPreset;
        std::vector<TimelinePatternTrack> Patterns;
        std::optional<TimelineFadeTrack>     Fade;
    };
    struct TimelineActiveSections
    {
        double Time = 0;
        // Outer index is the track; inner indices identify its half-open [Start, End) sections.
        // Curves on transform/property tracks have no sections and are evaluated at every time.
        // Particle tails may remain visible after a section stops emitting.
        std::vector<std::vector<size_t>> Activations, Animations, Particles, Audio;
        std::vector<size_t>              CameraCuts;
    };
    // Same clamping as Evaluate; loop=true wraps as Advance does, including exact Length -> 0.
    KANS_API TimelineActiveSections TimelineSectionsAt(const TimelineData&, double time, bool loop = false);
    using TimelineAsset = AnimationDataAsset<TimelineData, AssetType::Timeline>;
    using TimelineResolver = std::function<Ref<const TimelineAsset>(AssetID)>;
    KANS_API AnimationValidation ValidateTimelineTree(const TimelineData&, AssetID, const TimelineResolver&);
    KANS_API AnimationValidation ValidateTimeline(const TimelineData&);
    AnimationValidation ValidateTimelineParticleParameters(const TimelineParticleTrack&, const VfxSystemAsset&);
    KANS_API TimelineRange       TimelineBindingRange(const TimelineData&, const TimelineBinding&);
    enum class TimelineWrapMode : uint8_t
    {
        Hold,
        Reset
    };
    enum class TimelineClockSource : uint8_t
    {
        Timeline,
        Audio,
        MusicSet
    };
    struct TimelinePlayerComponent
    {
        AssetID                     Timeline;
        std::map<std::string, UUID> Bindings; // Stable binding ID -> scene UUID.
        bool                        PlayOnStart = true, Loop = false;
        double                      Speed    = 1;
        TimelineWrapMode            WrapMode = TimelineWrapMode::Hold;
        TimelineClockSource         ClockSource     = TimelineClockSource::Timeline;
        size_t                      AudioClockTrack = 0;
        double                      AudioOffset     = 0; // Seconds. Positive moves audio later.
        Ref<const TimelineAsset>    Source;
        Ref<class TimelinePlayer>   Player;
        TimelinePlayerComponent() = default;
        KANS_API                          TimelinePlayerComponent(const TimelinePlayerComponent& other);
        KANS_API TimelinePlayerComponent& operator=(const TimelinePlayerComponent& other);
        TimelinePlayerComponent(TimelinePlayerComponent&&) noexcept            = default;
        TimelinePlayerComponent& operator=(TimelinePlayerComponent&&) noexcept = default;
    };
    KANS_API bool operator==(const TimelinePlayerComponent&, const TimelinePlayerComponent&);
    class Scene;
    struct TimelineBoundState;
    class TimelineAudioPlayer;
    class AudioClipAsset;
    struct TimelineAudioStats
    {
        size_t ActiveVoices = 0;
        double DriftSeconds = 0; // Signed, from the active voice with the largest absolute drift.
    };
    class TimelinePlayer
    {
    public:
        KANS_API TimelinePlayer(Scene&, UUID owner, Ref<const TimelineAsset>);
        KANS_API ~TimelinePlayer();
        TimelinePlayer(const TimelinePlayer&)            = delete;
        TimelinePlayer& operator=(const TimelinePlayer&) = delete;
        std::function<void(const std::string&)> Diagnostic;
        std::function<void(UUID, const TimelinePropertyTrack&, glm::vec4)> PreviewField;
        KANS_API bool                                                      Play();
        void            Pause();
        KANS_API void                                                      Stop();
        KANS_API bool                                                      Seek(double time);
        KANS_API bool   Evaluate(double time); // Silent, including when playing. Does not change the playback cursor.
        void            Advance(double seconds);
        bool   CaptureBoundState(); // Idempotent until restore/Stop. Captures before PrepareAnimator mutates data.
        KANS_API void               RestoreBoundState();
        bool   SetBinding(const std::string& nameOrID, UUID entity);
        KANS_API TimelineAudioStats GetAudioStats() const;
        AudioVoiceHandle   GetAudioVoice(size_t track) const;
        // CPU fixtures may provide clips without a scene AssetManager.
        std::map<AssetID, Ref<const AudioClipAsset>> AudioClips;
        double Time() const { return m_Time; }
        bool   IsPlaying() const { return m_Playing; }
        const std::set<size_t>&          FiredEventIndices() const { return m_Fired; }
        bool WaitingForAssets() const { return m_WaitingForAssets; }
        const std::optional<AssetError>& Error() const { return m_Error; }
        using EventSink = std::function<void(const TimelineEvent&)>;
        uint64_t Subscribe(EventSink);
        uint64_t SubscribeFinished(std::function<void()>);
        void     Unsubscribe(uint64_t token);
        // CPU fixtures/editor can supply already loaded immutable assets.
        std::map<AssetID, Ref<const AnimationClipAsset>> Clips;
        std::map<AssetID, Ref<const TimelineAsset>> Timelines;
        std::map<AssetID, Ref<const SkeletonAsset>>      Skeletons;
        std::map<AssetID, Ref<const VfxSystemAsset>>     ParticleSystems;

    private:
        TimelinePlayerComponent*                  Component() const;
        bool Fail(std::string_view, std::string_view detail = {}, const void* track = nullptr);
        std::map<std::pair<const TimelinePattern*, size_t>, TimelinePhaseCache> m_Phases;
        struct Failure { std::string Message; bool Seen = false; };
        std::map<const void*, Failure> m_Failures;
        bool                                      CaptureEntity(UUID);
        bool                                      EvaluateAnimation(const TimelineAnimationTrack&, UUID, double);
        bool                                      EvaluateParticles(const TimelineParticleTrack&, UUID, double);
        std::vector<std::unique_ptr<TimelinePlayer>> m_Children;
        std::unique_ptr<TimelinePlayerComponent> m_Local;
        TimelinePlayer* m_Root=nullptr;
        void RestoreChildren();
        void                                      RemoveSpawned();
        void                                      RestoreCameras();
        void                                      CrossEvents(double from, double to, bool includeZero = false);
        void                                      Finish();
        friend class Scene;
        void                                      UpdateAudio(bool seek = false);
        std::unique_ptr<TimelineAudioPlayer>      m_Audio;
        Scene&                                    m_Scene;
        UUID                                      m_Owner;
        Ref<const TimelineAsset>                  m_Source;
        std::unique_ptr<TimelineBoundState>       m_State;
        std::map<std::string, UUID>               m_Spawned;
        std::set<size_t>                          m_Fired;
        double                                    m_Time    = 0;
        bool                                      m_Playing = false, m_Completed = false, m_Entered = false;
        uint64_t                                  m_NextToken = 1;
        std::map<uint64_t, EventSink>             m_Events;
        std::map<uint64_t, std::function<void()>> m_Finished;
        bool m_WaitingForAssets = false;
        std::optional<AssetError>                 m_Error;
    };
} // namespace Kans
