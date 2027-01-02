#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <map>
#include <optional>
#include <string>
#include <vector>
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/VFX/VfxWorld.h"

namespace Kans
{
    class AssetManager;
}

// ImGui-free editing behind the Particle System card: the assigned system's user parameters with
// the component's overrides (stored on the component and serialized with the scene), and the
// in-editor preview that plays, pauses, restarts and scrubs an effect in the edited scene without
// touching serialized state.
namespace Kans::ParticleSystemEditing
{
    struct UserParameterRow
    {
        Vfx::Parameter Spec;               // Name, type, default and range from the system.
        bool           Overridden = false; // The component stores a value.
        Vfx::Value     Value;              // The override, or the system default.
    };
    struct UserParameters
    {
        std::vector<UserParameterRow> Rows;
        // Overrides the system no longer declares (renamed, removed or retyped): dropped on the next
        // edit and ignored at runtime.
        std::vector<std::string> Warnings;
    };
    KANS_EDITOR_API UserParameters ListUserParameters(const ParticleSystemComponent&, const Vfx::CompiledSystem&);
    // The component with one override set (or reset to the system default); stale overrides dropped.
    KANS_EDITOR_API ParticleSystemComponent SetOverride(ParticleSystemComponent,
                                                        const Vfx::CompiledSystem&,
                                                        const std::string& name,
                                                        const Vfx::Value&  value);
    KANS_EDITOR_API ParticleSystemComponent ResetOverride(ParticleSystemComponent,
                                                          const Vfx::CompiledSystem&,
                                                          const std::string& name);

    // A new entity named `name` (the system's file name) that plays `system`; placed as PlaceEntity does.
    KANS_EDITOR_API Entity PlaceParticleSystem(Scene&                   scene,
                                               AssetID                  system,
                                               const std::string&       name,
                                               Entity                   parent   = {},
                                               std::optional<glm::vec3> position = {});

    // The compiled system the entity's component names: the running instance's, or the loaded asset.
    KANS_EDITOR_API Ref<const VfxSystemAsset> ResolveSystem(Scene&, Entity, AssetManager*);

    // ---- In-editor preview (edit mode only) ----
    enum class PreviewState
    {
        Authored, // The edit-mode preview runs as authored.
        Playing,
        Paused,
        Scrubbing // Seeked: the card owns the time until Play or Stop.
    };
    KANS_EDITOR_API PreviewState State(Scene&, Entity);
    // Each returns false when the effect has no running instance (no asset, or edit-mode preview off).
    KANS_EDITOR_API bool Play(Scene&, Entity);
    KANS_EDITOR_API bool Pause(Scene&, Entity);
    KANS_EDITOR_API bool Restart(Scene&, Entity);
    // Desired age in fixed steps, like the Timeline particle track.
    KANS_EDITOR_API bool Seek(Scene&, Entity, double seconds, float fixedStep = 1.f / 60);
    // Back to the authored state: a fresh run as the component describes it.
    KANS_EDITOR_API void   Stop(Scene&, Entity);
    KANS_EDITOR_API double Age(Scene&, Entity);
    // Live particle counts per emitter (name, count, capacity).
    struct EmitterCount
    {
        std::string Name;
        uint32_t    Count = 0, Capacity = 0;
    };
    KANS_EDITOR_API std::vector<EmitterCount> Counts(Scene&, Entity);
} // namespace Kans::ParticleSystemEditing
