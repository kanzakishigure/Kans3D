#pragma once
#include "Fog.h"

namespace Kans::FogMedium
{
    struct Volume
    {
        glm::mat4 WorldToLocal {1};
        glm::vec4 AlbedoDensity {0}, ShapeFalloff {0}, Noise {0}, Scroll {0};
    };
    template<class State>
    void CreateNoise(RenderHardware::Device& device, State& state)
    {
        using namespace RenderHardware;
        SamplerDesc noiseSampler;
        noiseSampler.U = noiseSampler.V = noiseSampler.W = AddressMode::Repeat;
        state.NoiseSampler                               = device.CreateSampler(noiseSampler);
        TextureDesc noise;
        noise.Dimension = TextureDimension::Texture3D;
        noise.Width = noise.Height = noise.Depth = 32;
        noise.PixelFormat                        = Format::R8Unorm;
        noise.Usage = RenderHardware::TextureUsage::Sampled | RenderHardware::TextureUsage::CopyDestination;
        state.Noise = device.CreateTexture(noise);
        std::array<uint8_t, 32 * 32 * 32> values;
        uint32_t                          h = 0x4f12e31a;
        for (auto& v : values)
        {
            h ^= h << 13;
            h ^= h >> 17;
            h ^= h << 5;
            v = uint8_t(h >> 24);
        }
        auto upload = device.CreateBuffer({values.size(), BufferUsage::CopySource, MemoryUsage::Upload});
        upload->Write(0, values.data(), values.size());
        auto commands = device.CreateCommandList();
        commands->CopyBufferToTexture(upload, 0, state.Noise, {});
        device.Submit(commands);
    }
    template<class Parameters, class View>
    auto Pack(Parameters& p, const FogSettings& settings, const View& view, float time)
    {
        p.Medium  = {settings.Density, settings.HeightFalloff, settings.BaseHeight, settings.Extinction};
        p.AlbedoG = {settings.Albedo, settings.Anisotropy};
        auto                               volumes = SelectFogVolumes(view.FogVolumes, view.Scene.sceneCamera.Position);
        std::array<Volume, FogVolumeLimit> packed;
        const auto                         wind = FogWindDisplacement(view.FogWind, time);
        for (size_t i = 0; i < volumes.size(); ++i)
        {
            const auto& v           = volumes[i];
            packed[i].WorldToLocal  = glm::inverse(v.Transform);
            packed[i].AlbedoDensity = {glm::clamp(v.Medium.Albedo, glm::vec3(0), glm::vec3(1)), v.Medium.Density};
            const auto& m           = v.Medium;
            const float scale       = m.Noise ? m.NoiseScale : settings.NoiseScale;
            packed[i].Noise         = {
                scale, m.Noise ? m.NoiseAmount : settings.NoiseAmount, m.Noise || settings.Noise ? 1 : 0, 0};
            // Reuse the global lookup for inherited noise with the same advection settings.
            if (!m.Noise && m.FollowWind == settings.FollowWind)
                packed[i].Noise.z = -1;
            packed[i].Scroll =
                glm::vec4(m.Noise || settings.Noise ? (m.Noise ? m.NoiseScroll : settings.NoiseScroll) * time -
                                                          (m.FollowWind ? wind * scale : glm::vec3(0)) :
                                                      glm::vec3(0),
                          0);
            packed[i].ShapeFalloff = {
                v.Medium.Shape == FogVolumeShape::Sphere ? 1 : 0, std::clamp(v.Medium.EdgeFalloff, 0.f, 1.f), 0, 0};
        }
        p.Noise = {settings.NoiseScale, settings.NoiseAmount, settings.Noise ? 1 : 0, float(volumes.size())};
        // Unused offsets must stay constant: they are part of the stationary beam history signature.
        p.Scroll = glm::vec4(settings.Noise ? settings.NoiseScroll * time -
                                                  (settings.FollowWind ? wind * settings.NoiseScale : glm::vec3(0)) :
                                              glm::vec3(0),
                             settings.StartDistance);
        return packed;
    }
} // namespace Kans::FogMedium
