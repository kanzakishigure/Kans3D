#pragma once

#include "Kans3D/Audio/AudioEngine.h"

namespace Kans
{
    class Scene;
    class AssetManager;

    // Silent, sample-counted audio supplies the same source clocks in a headless runtime.
    class HeadlessPlayback
    {
    public:
        explicit HeadlessPlayback(Scene& scene, bool runScripts = false);
        ~HeadlessPlayback();
        void Seek(AssetManager& assets, double seconds);
        void MixAudio(double seconds);

    private:
        Scene&             m_Scene;
        AudioEngine        m_Audio;
        std::vector<float> m_Samples;
        double             m_Fraction = 0;
    };
} // namespace Kans
