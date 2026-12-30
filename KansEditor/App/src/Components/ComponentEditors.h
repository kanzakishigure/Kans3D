#pragma once
#include <imgui.h>
#include <imgui_internal.h>
#include <filesystem>
#include <functional>
#include "Kans3D/Geometry/Shapes.h"
#include "Kans3D/Scene/Components/Components.h"
#include "ComponentRegistry.h"

namespace Kans
{
    class DebugDraw;
    struct VolumeProfileData;
    struct SkeletonData;
    namespace SecondaryMotionEditing
    {
        struct MotionPreset;
    }
} // namespace Kans

// Drawers of the built-in components, registered in ComponentEditors.cpp.
namespace Kans::ComponentEditors
{
    inline constexpr ImVec4 ErrorColor {0.95f, 0.38f, 0.35f, 1.0f};

    // Values a light starts with (Add and Reset), also the reset targets in its editor.
    void DefaultDirectionalLight(DirLightComponent& light);
    void DefaultPointLight(PointLightComponent& light);

    void DrawTransform(Entity entity, ComponentUI& ui);
    void DrawCamera(Entity entity, ComponentUI& ui);
    void                  DrawLine(Entity entity, ComponentUI& ui);
    void                  DrawTrail(Entity entity, ComponentUI& ui);
    void                  DrawSpriteAnimator(Entity entity, ComponentUI& ui);
    void DrawSprite(Entity entity, ComponentUI& ui);
    void                  DrawSpriteMask(Entity entity, ComponentUI& ui);
    void DrawUIScreen(Entity entity, ComponentUI& ui);
    void DrawUIWorld(Entity entity, ComponentUI& ui);
    void DrawTextComponent(Entity entity, ComponentUI& ui);
    void DrawDirectionalLight(Entity entity, ComponentUI& ui);
    void DrawPointLight(Entity entity, ComponentUI& ui);
    void DrawVolume(Entity entity, ComponentUI& ui);
    std::filesystem::path NewVolumeProfileFile(const std::filesystem::path& directory,
                                               const std::string&           stem = "NewVolume");
    bool DrawVolumeProfilePicker(AssetID& id, const std::function<void()>& picker,
                                 const std::function<AssetID()>& create);
    void DrawVolumeProfile(VolumeProfileData& data, ComponentUI& ui);
    void DrawIrradianceVolume(Entity entity, ComponentUI& ui);
    void DrawReflectionProbe(Entity entity, ComponentUI& ui);
    void DrawSpotLight(Entity entity, ComponentUI& ui);
    void                  DrawLight2D(Entity entity, ComponentUI& ui);
    void                  DrawCaster2D(Entity entity, ComponentUI& ui);
    void DrawAreaLight(Entity entity, ComponentUI& ui);
    void DrawFogVolume(Entity entity, ComponentUI& ui);
    void DrawScript(Entity entity, ComponentUI& ui);
    void DrawScriptSelection(Entity entity, ComponentUI& ui, const std::vector<Entity>& selection);
    void DrawPrefabInstance(Entity root, ComponentUI& ui);
    void DrawMesh(Entity entity, ComponentUI& ui);
    void DrawEditableMesh(Entity entity, ComponentUI& ui);
    void DrawAnimator(Entity entity, ComponentUI& ui);
    void DrawJointLimits(DebugDraw&, Scene&, Entity);
    void                  DrawPoseDrivers(Entity, ComponentUI&);
    void                  DrawPoseCones(DebugDraw&, Scene&, Entity);
    void DrawIK(Entity entity, ComponentUI& ui);
    void DrawAimConstraint(Entity entity, ComponentUI& ui);
    void DrawParentLines(Scene&, Entity, const std::function<void(glm::vec3, glm::vec3, ImU32, float)>&);
    inline Scene* AnchorPickScene = nullptr;
    inline UUID AnchorPickOwner = 0;
    void DrawSurfaceAnchor(Entity entity, ComponentUI& ui);
    bool PreviewAnchor(Scene&, Entity, glm::vec3 origin, glm::vec3 direction, bool commit,
                       const std::function<void(glm::vec3, glm::vec3, ImU32, float)>&);
    void DrawMultiParentConstraint(Entity entity, ComponentUI& ui);
    void DrawShapeKeys(Entity entity, ComponentUI& ui);
    void DrawTimelinePlayer(Entity entity, ComponentUI& ui);
    // Audio (AudioComponentEditors.cpp).
    void DrawAudioSource(Entity entity, ComponentUI& ui);
    void DrawAudioListener(Entity entity, ComponentUI& ui);
    void DrawAudioReverbZone(Entity entity, ComponentUI& ui);
    // Where the audio cards drew their controls in the last frame (screen space), and what they
    // showed, for tooltips and UI tests.
    struct AudioCardBoxes
    {
        struct SourceBoxes
        {
            ImRect AttenuationAsset, AttenuationPreview, Shape[4], Size[3], ReverbZoneSend, LfeSend, PinToCenter;
            bool   PinToCenterEnabled = false, ModelOverridden = false;
            ImRect Kind[3], Channels, SampleRate; // Source kind buttons (Clip, Event, Generator) and the format.
            std::vector<std::pair<uint32_t, ImRect>> SampleRates; // Items of the open sample rate list.
            std::string                              Underruns;   // The Play-mode counter, as drawn.
        } Source;
        struct ZoneBoxes
        {
            ImRect Shape[2], Size[3], FadeDistance, Bus, SendLevel, Priority;
            bool   MissingBus = false;
        } Zone;
        std::string ListenerSlot; // "Listener 1", "Inactive — over the limit of 4"...
    };
    AudioCardBoxes& LastAudioCardBoxes();
    // The Spatializer and Occlusion rows (Audio Source card, AudioEvent editor, Project Settings > Audio),
    // as the last frame drew them: each row's value and its override toggle, the items of an open list
    // (the spatializer's -1 is Inherit, the layer list's 32 is Everything and 33 Nothing) and the
    // Play-mode readouts. A row not drawn has an empty rectangle.
    struct AudioSpatialBoxes
    {
        struct Field
        {
            ImRect Value, Override;
        };
        ImRect                                   Spatializer, Blend;
        std::vector<std::pair<int, ImRect>>      SpatializerItems, ModeItems, TransmissionItems;
        std::vector<std::pair<uint32_t, ImRect>> LayerItems;
        Field       Mode, Radius, Samples, Transmission, OcclusionStrength, TransmissionStrength, Layers;
        std::string StereoHint; // The non-stereo note, as drawn ("" when none).
        // Play readouts: the spatializer heard (and why a HRTF voice is panned), occlusion, transmission bands.
        std::string LiveSpatializer, LiveOcclusion, LiveTransmission;
    };
    AudioSpatialBoxes& LastAudioSpatialBoxes();
    // A spatializer dropdown: Inherit (showing `inherited` and where it comes from), Panning, HRTF. Its boxes go to
    // `boxes` (an editor's own), else to LastAudioSpatialBoxes.
    bool AudioSpatializerRow(std::optional<AudioSpatializer>& value,
                             AudioSpatializer                 inherited,
                             const char*                      from,
                             AudioSpatialBoxes*               boxes = nullptr);
    // The occlusion settings: each row's toggle overrides the value `event` (when it sets the field) or
    // `fallback` (named `fallbackName`, e.g. "the project default") would give. Source radius and samples
    // show for Volumetric only, a strength only while its mode is on. True when changed. Boxes as AudioSpatializerRow.
    bool AudioOcclusionRows(AudioOcclusionOverrides&       value,
                            const AudioOcclusionOverrides* event,
                            const AudioOcclusionSettings&  fallback,
                            const char*                    fallbackName,
                            AudioSpatialBoxes*             boxes = nullptr);
    // The physics material editor's Acoustics rows: the preset dropdown (a choice fills the values; any
    // other values read Custom), absorption and transmission per band, scattering. True when changed.
    struct AcousticBoxes
    {
        ImRect                              Preset, Absorption[3], Transmission[3], Scattering;
        std::vector<std::pair<int, ImRect>> PresetItems;
        std::string                         PresetLabel;
    };
    bool AcousticMaterialRows(AcousticMaterial& material, AcousticBoxes* boxes = nullptr);
    // Whether `bus` is a bus of `engine`'s layout (the default layout without one).
    bool HasAudioBus(const AudioEngine* engine, const std::string& bus);
    // The mixer bus a sound plays through as a grid row: a dropdown of `engine`'s buses (the default
    // layout without one). A name the layout lacks is kept and shown as missing (`missing` says what
    // that means); `inherited` (when not null) is the hint of a value another asset provides; reset
    // goes to `fallback`. True when changed.
    bool AudioBusRow(const char*        label,
                     std::string&       bus,
                     const AudioEngine* engine,
                     const char*        inherited,
                     const char*        fallback = MasterAudioBus,
                     const char*        missing  = nullptr,
                     ImRect*            box      = nullptr);
    // A compact dropdown of `engine`'s buses (the default layout without one); `empty` (when given) names
    // the empty choice. A name the layout lacks is kept and shown as missing. True when changed.
    bool AudioBusCombo(const char* id, std::string& bus, const AudioEngine* engine, const char* empty = nullptr);
    // The Music Set Player card: the set (published Music Sets), bus override, initial state (the set's
    // states), play on start and parameter start values (the set's parameters, reset to its default); in
    // Play, the running player's state, segment and bar.beat, transport, state buttons and live parameter
    // sliders that drive it. The boxes are where the last frame drew them, for tooltips and UI tests.
    void DrawMusicSetPlayer(Entity entity, ComponentUI& ui);
    struct MusicSetCardBoxes
    {
        ImRect                                      Asset, Bus, InitialState, PlayOnStart, Play, Stop;
        std::vector<std::pair<std::string, ImRect>> StateItems;     // The open initial-state list ("": first).
        std::vector<std::pair<std::string, ImRect>> Parameters;     // Start-value sliders.
        std::vector<std::pair<std::string, ImRect>> LiveStates;     // Play: state buttons.
        std::vector<std::pair<std::string, ImRect>> LiveParameters; // Play: live sliders.
        std::string                                 Live, Pending, Warning;
    };
    MusicSetCardBoxes& LastMusicSetCardBoxes();
    // A send level in dB with Off (-inf) at the field's left end; reset turns it off. True when changed.
    bool AudioSendRow(const char* label, float& db, const char* tooltip = nullptr, ImRect* box = nullptr);
    // The Stats panel's Audio card: the engine, its voices and concurrency groups, timeline audio and,
    // in Play, the events triggered so far (by the name `eventName` gives; an empty name hides one).
    struct AudioStatsInput
    {
        const AudioEngine*                  Engine               = nullptr;
        size_t                              TimelineVoices       = 0;
        double                              TimelineDriftSeconds = 0;
        bool                                Playing              = false;
        std::function<std::string(AssetID)> EventName;
    };
    void DrawAudioStats(const AudioStatsInput& input);
    // Video (VideoPlayerEditors.cpp): the Video Player card and the Stats panel's Video card.
    void DrawVideoPlayer(Entity entity, ComponentUI& ui);
    void DrawVideoStats(const VideoPlayerStats& stats);
    // Physics (PhysicsComponentEditors.cpp).
    void RegisterPhysics2DEditors(ComponentRegistry&);
    void DrawRigidBody(Entity entity, ComponentUI& ui);
    void DrawBoxCollider(Entity entity, ComponentUI& ui);
    void DrawSphereCollider(Entity entity, ComponentUI& ui);
    void DrawCapsuleCollider(Entity entity, ComponentUI& ui);
    void DrawMeshCollider(Entity entity, ComponentUI& ui);
    void DrawCharacterController(Entity entity, ComponentUI& ui);
    void DrawJoint(Entity entity, ComponentUI& ui);
    // Ragdolls, vehicles and fields (RagdollVehicleFieldEditors.cpp).
    void DrawRagdoll(Entity entity, ComponentUI& ui);
    // Particle System: the system with Open, playback, user parameter overrides, layers and the
    // in-editor preview (ParticleSystemEditors.cpp).
    void DrawParticleSystem(Entity entity, ComponentUI& ui);
    void DrawVehicle(Entity entity, ComponentUI& ui);
    void DrawWindZone(Entity entity, ComponentUI& ui);
    void DrawForceField(Entity entity, ComponentUI& ui);
    // Secondary motion (SecondaryMotionEditors.cpp).
    void DrawSpringBone(Entity entity, ComponentUI& ui);
    void DrawMotionCollider(Entity entity, ComponentUI& ui);
    void DrawGeometryCache(Entity entity, ComponentUI& ui);
    void DrawCloth(Entity entity, ComponentUI& ui);
    // Where the preset menus look: the editor's built-in presets and the project's own (empty: none).
    void SetMotionPresetDirectories(std::filesystem::path builtIn, std::filesystem::path project);
    // The preset menu's items for spring (or cloth) values: apply one, Save as preset (from `capture`),
    // and the project presets' Rename and Delete. True when one was applied.
    bool MotionPresetMenuItems(bool                                                                  spring,
                               const std::function<SecondaryMotionEditing::MotionPreset()>&           capture,
                               const std::function<void(const SecondaryMotionEditing::MotionPreset&)>& apply);
    // Friction, bounciness and their combine modes as grid rows; true when changed.
    bool PhysicsMaterialRows(PhysicsMaterialValues& values);
    // A joint of `skeleton` (empty = none) as a grid row; true when changed.
    bool JointCombo(const char* label, std::string& joint, const SkeletonData* skeleton);
    void DrawMaterialParameterDrivers(Entity entity, ComponentUI& ui);
    // Picks an entity of the scene (or one dragged from the Hierarchy); 0 = none. True when changed.
    bool        EntityField(const char* label, uint64_t& id, Scene* scene);
    bool        EntityActionField(const char* label, uint64_t& id, Scene* scene, const char* action);
    // Only entities `accept` takes are listed (and dropped); `none` names the 0 entry.
    bool        EntityField(const char*                        label,
                            uint64_t&                          id,
                            Scene*                             scene,
                            const std::function<bool(Entity)>& accept,
                            const char*                        none);
    // The value cell of such a row, for rows with their own label. `refused` follows the name of a chosen entity that
    // `accept` does not take.
    bool        EntityCombo(const char*                        label,
                            uint64_t&                          id,
                            Scene*                             scene,
                            const std::function<bool(Entity)>& accept,
                            const char*                        none,
                            const char*                        refused = "",
                            float                              reserve = 0);
    // The value cell of a script's field that holds an entity by what is on it: a component `type` or a script (`classes`
    // are the ones that derive from it). With several such scripts on the entity a second list says which; slot 0 is the
    // first.
    bool        ScriptReferenceCombo(const char*                     label,
                                     uint64_t&                       id,
                                     uint64_t&                       slot,
                                     Scene*                          scene,
                                     const std::string&              type,
                                     const std::vector<std::string>& classes);
    const char* ShapeName(ShapeType type);
    // Adds a generated shape resting on the ground plane at the entity's position.
    void CreateShape(Entity entity, ShapeType type);
} // namespace Kans::ComponentEditors
