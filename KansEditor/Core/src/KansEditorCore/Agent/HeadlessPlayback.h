#pragma once

#include "Kans3D/Audio/AudioEngine.h"

namespace Kans
{
    class Scene;

    // Silent, sample-counted audio supplies the same source clocks in a headless runtime.
    class HeadlessPlayback
    {
    public:
        explicit HeadlessPlayback(Scene& scene, bool runScripts = false);
        ~HeadlessPlayback();
        void Seek(double seconds);
        void MixAudio(double seconds);
        void Update(double seconds);
        void UpdateAnimations(double seconds);

    private:
        void UpdateUI(double seconds);
        Scene&             m_Scene;
        AudioEngine        m_Audio;
        std::vector<float> m_Samples;
        double             m_Fraction = 0;
    };
} // namespace Kans
