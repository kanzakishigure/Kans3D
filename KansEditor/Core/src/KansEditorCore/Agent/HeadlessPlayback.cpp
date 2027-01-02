#include "HeadlessPlayback.h"

#include <cmath>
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

    void HeadlessPlayback::Seek(double seconds)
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
                    if (timeline.Loop && timeline.Source && timeline.Source->GetData().Length > 0)
                        cursor = std::fmod(cursor, timeline.Source->GetData().Length);
                    if (!timeline.Player->Seek(cursor))
                        throw std::runtime_error("Cannot seek timeline " + timeline.Timeline.ToString());
                }
            }
            if (entity.HasComponent<VideoPlayerComponent>())
                m_Scene.SeekVideo(entity, seconds * entity.GetComponent<VideoPlayerComponent>().Speed);
        }
    }

    void HeadlessPlayback::UpdateUI(double seconds)
    {
        UIInputState input;
        input.GameFocused   = false;
        input.PointerInside = false;
        m_Scene.UpdateUI(input, {{0, 0}, glm::vec2(m_Scene.GetViewportSize())}, float(seconds));
    }

    void HeadlessPlayback::UpdateAnimations(double seconds)
    {
        UpdateUI(seconds);
        m_Scene.UpdateAnimations(seconds);
    }

    void HeadlessPlayback::Update(double seconds)
    {
        MixAudio(seconds);
        UpdateUI(seconds);
        m_Scene.OnUpdate(TimeStep(seconds));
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
