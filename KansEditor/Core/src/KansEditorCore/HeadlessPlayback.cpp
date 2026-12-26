#include "HeadlessPlayback.h"

#include <cmath>
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Scene/Scene.h"

namespace Kans
{
    HeadlessPlayback::HeadlessPlayback(Scene& scene, bool runScripts) : m_Scene(scene)
    {
        AudioEngineConfig config;
        config.Mode = AudioOutputMode::Offline;
        if (const auto error = m_Audio.Init(config))
            throw std::runtime_error(*error);
        m_Scene.SetAudioEngine(&m_Audio);
        try
        {
            m_Scene.OnRuntimeStart({runScripts});
        }
        catch (...)
        {
            m_Scene.OnRuntimeStop();
            m_Scene.SetAudioEngine(nullptr);
            throw;
        }
    }

    HeadlessPlayback::~HeadlessPlayback()
    {
        m_Scene.OnRuntimeStop();
        m_Scene.SetAudioEngine(nullptr);
    }

    void HeadlessPlayback::Seek(AssetManager& assets, double seconds)
    {
        auto entities = m_Scene.GetRootEntities();
        for (size_t i = 0; i < entities.size(); ++i)
        {
            auto       entity   = entities[i];
            const auto children = m_Scene.GetChildren(entity);
            entities.insert(entities.end(), children.begin(), children.end());
            if (entity.HasComponent<AudioSourceComponent>())
                m_Scene.SetAudioSourceTime(entity, seconds);
            if (entity.HasComponent<TimelinePlayerComponent>())
            {
                const auto& timeline = entity.GetComponent<TimelinePlayerComponent>();
                if (timeline.Player && timeline.PlayOnStart)
                {
                    auto cursor = seconds * timeline.Speed;
                    if (timeline.Loop)
                    {
                        const auto loaded = assets.Load<TimelineAsset>(timeline.Timeline);
                        if (const auto* asset = std::get_if<Ref<const TimelineAsset>>(&loaded))
                        {
                            const auto length = (*asset)->GetData().Length;
                            if (length > 0)
                                cursor = std::fmod(cursor, length);
                        }
                    }
                    if (!timeline.Player->Seek(cursor))
                        throw std::runtime_error("Cannot seek timeline " + timeline.Timeline.ToString());
                }
            }
            if (entity.HasComponent<VideoPlayerComponent>())
                m_Scene.SeekVideo(entity, seconds * entity.GetComponent<VideoPlayerComponent>().Speed);
        }
    }

    void HeadlessPlayback::MixAudio(double seconds)
    {
        const double samples = seconds * m_Audio.GetSampleRate() + m_Fraction;
        const auto   frames  = static_cast<uint64_t>(samples);
        m_Fraction           = samples - double(frames);
        if (frames)
        {
            m_Samples.resize(frames * m_Audio.GetOutputFormat().Channels);
            m_Audio.Render(m_Samples.data(), frames);
        }
    }
} // namespace Kans
