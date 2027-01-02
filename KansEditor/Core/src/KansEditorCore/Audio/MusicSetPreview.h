#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <map>
#include <memory>
#include <optional>
#include <string>
#include "Kans3D/Audio/Playback/AudioClipRegistry.h"
#include "Kans3D/Audio/Playback/MusicSetPlayer.h"

namespace Kans
{
    class AssetManager;

    // Auditions the music set being edited outside Play mode: Play loads a snapshot of the edited data
    // into a MusicSetPlayer of its own (stems resolved through the asset manager) and starts a state;
    // state, parameter and stinger requests go to that player. An edit while it plays reloads the
    // snapshot and resumes the same state at the same position. Separate from scene audio. The engine
    // and asset manager must outlive their binding: Bind(nullptr, nullptr) before either goes away.
    class MusicSetPreview
    {
    public:
        KANS_EDITOR_API MusicSetPreview();
        ~MusicSetPreview() { Bind(nullptr, nullptr); }
        MusicSetPreview(const MusicSetPreview&)            = delete;
        MusicSetPreview& operator=(const MusicSetPreview&) = delete;

        KANS_EDITOR_API void Bind(AudioEngine* engine, AssetManager* assets);
        bool IsAvailable() const { return m_Engine && m_Assets && m_Engine->IsInitialized(); }

        // Loads `data` and plays `state` (empty: the first). False with the reason in GetError otherwise.
        KANS_EDITOR_API bool Play(const MusicSetData& data, const std::string& state = {});
        KANS_EDITOR_API void Stop();
        KANS_EDITOR_API bool IsPlaying() const;
        KANS_EDITOR_API bool SetState(const std::string& state);
        KANS_EDITOR_API bool SetParameter(const std::string& name, float value);
        KANS_EDITOR_API bool TriggerStinger(const std::string& name);
        // Once per frame: runs the player, and reloads it when `revision` (the document's) changed while playing.
        KANS_EDITOR_API void Update(const MusicSetData& data, uint64_t revision);

        KANS_EDITOR_API std::optional<MusicSetPosition> GetPosition() const;
        KANS_EDITOR_API std::optional<MusicSetPendingTransition> GetPendingTransition() const;
        // The value the player uses (the parameter's default until set); none when not loaded.
        KANS_EDITOR_API std::optional<float> GetParameter(const std::string& name) const;
        const std::string&   GetError() const { return m_Error; }
        MusicSetPlayer*      GetPlayer() { return m_Player.get(); }

    private:
        bool Load(const MusicSetData& data);

        AudioEngine*                                 m_Engine = nullptr;
        AssetManager*                                m_Assets = nullptr;
        AssetID                                      m_ID;
        std::unique_ptr<AudioClipRegistry>           m_Clips;
        std::unique_ptr<MusicSetPlayer>              m_Player;
        std::map<AssetID, Ref<const AudioClipAsset>> m_Loaded;
        std::map<std::string, float>                 m_Parameters; // Set during the audition, kept across reloads.
        std::string                                  m_Error;
        uint64_t                                     m_Revision = 0;
        bool                                         m_Playing  = false;
    };
} // namespace Kans
