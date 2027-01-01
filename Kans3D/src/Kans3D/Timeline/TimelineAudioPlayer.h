#pragma once
#include "Kans3D/Core/Base/Api.h"

#include "Kans3D/Audio/Playback/AudioClipRegistry.h"
#include "Timeline.h"

namespace Kans
{
    // Main-thread audio transport, shared by scene playback and editor preview. The engine
    // must outlive this player. The clip resolver can return null while an asset is loading.
    class TimelineAudioPlayer
    {
    public:
        using ClipResolver    = std::function<Ref<const AudioClipAsset>(AssetID)>;
        using SpatialResolver = std::function<std::optional<AudioSpatialParams>(const std::string& binding)>;
        static constexpr double SeekDriftSeconds = .050;
        // A game clock that keeps lagging (frame rate below the app's dt clamp) would otherwise
        // restart the streamed voices every few frames, which is heard as stutter and then silence.
        static constexpr double MinDriftResyncSeconds = 1;
        // Drift this large (a hitch or clock jump) is corrected at once, even during the cooldown.
        static constexpr double ImmediateResyncDriftSeconds = .5;

        KANS_API TimelineAudioPlayer(AudioEngine&,
                                     Ref<const TimelineAsset>,
                                     ClipResolver,
                                     SpatialResolver = {},
                                     uint64_t owner  = 0);
        KANS_API ~TimelineAudioPlayer();

        KANS_API void Play(double time, double speed = 1, double offset = 0, std::optional<size_t> masterTrack = {});
        KANS_API void Update(double time, double speed = 1, double offset = 0, std::optional<size_t> masterTrack = {});
        KANS_API void Pause();
        void SetGamePaused(bool paused);
        // A playing seek rearms playback at the cursor. A paused seek is silent.
        void Seek(double time);
        // Silent editor scrubbing. Play(Time(), ...) resumes from the new cursor.
        KANS_API void Scrub(double time);
        void Stop();

        double                Time() const { return m_Time; }
        KANS_API std::optional<double> GetClockTime(size_t track) const;
        TimelineAudioStats    GetStats() const { return m_Stats; }
        AudioVoiceHandle      GetTrackVoice(size_t track) const;

    private:
        struct Voice
        {
            AudioVoiceHandle Handle;
            uint64_t         Start = 0, Stop = 0;
            double           SourceDuration = 0;
            float            Volume         = 1;
        };

        void         ClearVoices();
        void         Reanchor();
        void         Schedule();
        void         ScheduleClip(size_t track, size_t clip, uint64_t writable);
        void         Measure();
        uint64_t     FrameAt(double timelineTime) const;
        double       HeardFrame() const;
        const Voice* ActiveVoice(size_t track, size_t& clip, double heard) const;

        AudioEngine&                         m_Engine;
        Ref<const TimelineAsset>             m_Source;
        ClipResolver                         m_ResolveClip;
        SpatialResolver                      m_ResolveSpatial;
        uint64_t                             m_OwnerEntity;
        AudioClipRegistry                    m_Clips;
        std::map<AssetID, AudioSoundID>      m_Sounds;
        std::vector<std::map<size_t, Voice>> m_Voices;
        bool                                 m_Playing = false;
        double                               m_Time = 0, m_Speed = 1, m_Offset = 0, m_AnchorTime = 0;
        uint64_t                             m_AnchorFrame = 0;
        std::optional<size_t>                m_MasterTrack;
        std::optional<uint64_t>              m_GamePauseFrame;
        std::optional<double>                m_LastDriftResync; // Listener frame of the last drift correction.
        TimelineAudioStats                   m_Stats;
    };
} // namespace Kans
