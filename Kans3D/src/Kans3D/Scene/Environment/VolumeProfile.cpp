#include "kspch.h"
#include "VolumeProfile.h"
#include "Kans3D/Renderer/View/RenderWorld.h"
#include "Kans3D/Scene/Scene.h"
#include "Kans3D/Scene/Entity.h"
#include <yaml-cpp/yaml.h>

namespace Kans
{
    namespace
    {
        template<class T>
        using Stored = std::conditional_t<std::is_enum_v<T>, int, T>;

        template<class T>
        constexpr bool Continuous = std::is_same_v<T, float> || std::is_same_v<T, glm::vec2> || std::is_same_v<T, glm::vec3>;
    }

    const std::vector<VolumeParameter>& VolumeParameters()
    {
#define PARAM(root, Settings, obj, field, group, label, choices, ...) \
        {root "." #field, group, label, VolumeValue(Stored<decltype(Settings{}.field)>{}).index(), \
         Continuous<decltype(Settings{}.field)>, choices, \
         [](const PostProcessSettings& post, const EnvironmentSettings& env) -> VolumeValue { \
             return Stored<decltype(Settings{}.field)>(obj.field); \
         }, \
         [](PostProcessSettings& post, EnvironmentSettings& env, const VolumeValue& value) { \
             using T = decltype(Settings{}.field); \
             obj.field = T(std::get<Stored<T>>(value)); \
         }, __VA_ARGS__}
#define POST(...) PARAM("PostProcess", PostProcessSettings, post, __VA_ARGS__)
#define ENV(...) PARAM("Environment", EnvironmentSettings, env, __VA_ARGS__)
        static const std::vector<VolumeParameter> parameters {
            POST(ToneMapping, "Post Processing", "Tone mapping", "ACES\0Standard (none)\0AgX\0Khronos PBR Neutral\0AgX Punchy\0AgX Golden\0"),
            POST(FilterSize, "Post Processing", "Pixel filter", nullptr, 0.05f, 0.0f, 4.0f, "%.2f px"),
            POST(Exposure.Mode, "Exposure", "Mode", "Manual\0Physical camera\0Automatic (histogram)\0"),
            POST(Exposure.ManualEV100, "Exposure", "EV100", nullptr, .1f, -24, 32, "%.2f"),
            POST(Exposure.Compensation, "Exposure", "Compensation", nullptr, .1f, -24, 24, "%.2f stops"),
            POST(Exposure.Camera.Aperture, "Physical Camera", "Aperture", nullptr, .1f, .1f, 128, "f/%.2f"),
            POST(Exposure.Camera.ShutterSeconds, "Physical Camera", "Shutter", nullptr, .001f, .000001f, 3600, "%.3f s"),
            POST(Exposure.Camera.ISO, "Physical Camera", "ISO", nullptr, 1, 1, 1000000, "%.0f"),
            POST(Exposure.Camera.FocalLengthMm, "Physical Camera", "Focal length", nullptr, .1f, 1, 1000, "%.1f mm"),
            POST(Exposure.Camera.SensorHeightMm, "Physical Camera", "Sensor height", nullptr, .1f, 1, 100, "%.1f mm"),
            POST(Exposure.Automatic.HistogramMinEV, "Auto Exposure", "Histogram min", nullptr, .01f, -32.0f, 31.0f, "%.2f EV"),
            POST(Exposure.Automatic.HistogramMaxEV, "Auto Exposure", "Histogram max", nullptr, .01f, -31.0f, 64.0f, "%.2f EV"),
            POST(Exposure.Automatic.LowPercentile, "Auto Exposure", "Low percentile", nullptr, .01f, 0.0f, 0.99f, "%.2f"),
            POST(Exposure.Automatic.HighPercentile, "Auto Exposure", "High percentile", nullptr, .01f, 0.001f, 1.0f, "%.2f"),
            POST(Exposure.Automatic.CentreWeight, "Auto Exposure", "Centre weight", nullptr, .01f, 0.0f, 1.0f, "%.2f"),
            POST(Exposure.Automatic.MinEV, "Auto Exposure", "Min EV", nullptr, .01f, -24.0f, 32.0f, "%.2f"),
            POST(Exposure.Automatic.MaxEV, "Auto Exposure", "Max EV", nullptr, .01f, -24.0f, 32.0f, "%.2f"),
            POST(Exposure.Automatic.SpeedUp, "Auto Exposure", "Speed up", nullptr, .01f, 0.0f, 100.0f, "%.2f"),
            POST(Exposure.Automatic.SpeedDown, "Auto Exposure", "Speed down", nullptr, .01f, 0.0f, 100.0f, "%.2f"),
            POST(DepthOfField.Mode, "Depth of Field", "Mode", "Off\0Physical\0Manual\0"),
            POST(DepthOfField.FocusDistance, "Depth of Field", "Focus distance", nullptr, .01f, .001f, 1e6f, "%.3f m"),
            POST(DepthOfField.FocusTarget, "Depth of Field", "Focus target", nullptr),
            POST(DepthOfField.NearFocus, "Depth of Field", "Near focus", nullptr, .01f, 0, 1e6f, "%.3f m"),
            POST(DepthOfField.FarFocus, "Depth of Field", "Far focus", nullptr, .01f, 0, 1e6f, "%.3f m"),
            POST(DepthOfField.NearBlend, "Depth of Field", "Near blend", nullptr, .01f, .001f, 1e6f, "%.3f m"),
            POST(DepthOfField.FarBlend, "Depth of Field", "Far blend", nullptr, .01f, .001f, 1e6f, "%.3f m"),
            POST(DepthOfField.MaxCoCPercent, "Depth of Field", "Maximum CoC", nullptr, .05f, 0, 10, "%.2f %% height"),
            POST(DepthOfField.BokehStrength, "Depth of Field", "Bokeh highlights", nullptr, .01f, 0, 4, "%.2f"),
            POST(DepthOfField.Samples, "Depth of Field", "Samples", nullptr),
            POST(ColorGrading.Temperature, "Color Grading", "Temperature", nullptr, 10, 1000, 40000, "%.0f K"),
            POST(ColorGrading.Tint, "Color Grading", "Tint", nullptr, .01f, -1, 1, "%.2f"),
            POST(ColorGrading.Contrast, "Color Grading", "Contrast", nullptr, .01f, 0, 4, "%.2f"),
            POST(ColorGrading.Saturation, "Color Grading", "Saturation", nullptr, .01f, 0, 4, "%.2f"),
            POST(ColorGrading.Lift, "Color Grading", "Lift", nullptr),
            POST(ColorGrading.Gamma, "Color Grading", "Gamma", nullptr),
            POST(ColorGrading.Gain, "Color Grading", "Gain", nullptr),
            POST(ColorGrading.LUT, "Color Grading", "LUT", nullptr),
            POST(ColorGrading.Contribution, "Color Grading", "Contribution", nullptr, .01f, 0, 1, "%.2f"),
            POST(Bloom.Enabled, "Bloom", "Enabled", nullptr),
            POST(Bloom.Threshold, "Bloom", "Threshold", nullptr, 0.01f, 0.0f, 65472.0f, "%.3f"),
            POST(Bloom.Knee, "Bloom", "Knee", nullptr, 0.01f, 0.0f, 1.0f, "%.3f"),
            POST(Bloom.Clamp, "Bloom", "Clamp", nullptr, 10.0f, 0.0f, 65472.0f, "%.0f"),
            POST(Bloom.Intensity, "Bloom", "Intensity", nullptr, 0.01f, 0.0f, 128, "%.3f"),
            POST(Bloom.Scatter, "Bloom", "Scatter", nullptr, 0.01f, 0.0f, 1.0f, "%.3f"),
            POST(Bloom.Tint, "Bloom", "Tint", nullptr),
            POST(Bloom.HighQualityFiltering, "Bloom", "High quality", nullptr),
            POST(Bloom.Mode, "Bloom", "Mode", "Additive\0Energy conserving\0"),
            POST(Bloom.DirtTexture, "Bloom", "Lens dirt", nullptr),
            POST(Bloom.DirtIntensity, "Bloom", "Dirt intensity", nullptr, 0.01f, 0.0f, 128.0f, "%.3f"),
            POST(Bloom.AnamorphicRatio, "Bloom", "Anamorphic ratio", nullptr, .01f, -1, 1, "%.3f"),
            POST(Lens.Vignette.Intensity, "Vignette", "Intensity", nullptr, .01f, 0, 1, "%.3f"),
            POST(Lens.Vignette.Smoothness, "Vignette", "Smoothness", nullptr, .01f, 0, 1, "%.3f"),
            POST(Lens.Vignette.Roundness, "Vignette", "Roundness", nullptr, .01f, 0, 1, "%.3f"),
            POST(Lens.Vignette.Center, "Vignette", "Center", nullptr, .01f, 0, 1),
            POST(Lens.Vignette.Color, "Vignette", "Color", nullptr),
            POST(Lens.ChromaticAberration.Intensity, "Chromatic Aberration", "Intensity", nullptr, .01f, 0, 1, "%.3f"),
            POST(Lens.ChromaticAberration.Samples, "Chromatic Aberration", "Samples", nullptr, 1, 3, 8),
            POST(Lens.FilmGrain.Intensity, "Film Grain", "Intensity", nullptr, .01f, 0, 1, "%.3f"),
            POST(Lens.FilmGrain.Response, "Film Grain", "Response", nullptr, .01f, 0, 1, "%.3f"),
            POST(Lens.FilmGrain.Size, "Film Grain", "Size", nullptr, .01f, 1, 3, "%.3f"),
            POST(Lens.Halation.Intensity, "Halation", "Intensity", nullptr, .01f, 0, 1, "%.3f"),
            POST(Lens.Halation.Threshold, "Halation", "Threshold", nullptr, .01f, 0, 65472, "%.3f"),
            POST(Lens.Halation.Radius, "Halation", "Radius", nullptr, .01f, 1, 32, "%.3f"),
            POST(Lens.Halation.Tint, "Halation", "Tint", nullptr),
            ENV(DiffuseIntensity, "Lighting", "Diffuse", nullptr, 0.01f, 0.0f, 16.0f, "%.3f"),
            ENV(SpecularIntensity, "Lighting", "Specular", nullptr, 0.01f, 0.0f, 16.0f, "%.3f"),
            ENV(Rotation, "Sky", "Rotation", nullptr, 0.5, -360, 720, "%.1f\xC2\xB0"),
            ENV(SkyboxIntensity, "Sky", "Sky brightness", nullptr, 0.01f, 0.0f, 16.0f, "%.3f"),
            ENV(ShowSkybox, "Sky", "Show sky", nullptr),
            ENV(BackgroundColor, "Sky", "Background", nullptr),
            ENV(SurfaceWetness, "Weather", "Surface wetness", nullptr, .01f, 0.f, 1.f, "%.2f"),
            ENV(Fog.Enabled, "Volumetric fog", "Enabled", nullptr),
            ENV(Fog.Density, "Volumetric fog", "Density", nullptr, .001f, 0, 100, "%.4f"),
            ENV(Fog.HeightFalloff, "Volumetric fog", "Height falloff", nullptr, .01f, 0, 100, "%.3f"),
            ENV(Fog.BaseHeight, "Volumetric fog", "Base height", nullptr, .1f, -10000, 10000, "%.2f m"),
            ENV(Fog.Albedo, "Volumetric fog", "Albedo", nullptr),
            ENV(Fog.Extinction, "Volumetric fog", "Extinction", nullptr, .01f, 0, 100, "%.3f"),
            ENV(Fog.Anisotropy, "Volumetric fog", "Anisotropy", nullptr, .01f, -.95f, .95f, "%.3f"),
            ENV(Fog.StartDistance, "Volumetric fog", "Start distance", nullptr, .1f, 0, 10000, "%.2f m"),
            ENV(Fog.VolumetricFogDistance, "Volumetric fog", "Distance", nullptr, 1, .1f, 10000, "%.1f m"),
            ENV(Fog.GridPixelSize, "Volumetric fog", "Grid pixel size", nullptr, 1, 2, 64),
            ENV(Fog.DepthSlices, "Volumetric fog", "Depth slices", nullptr, 1, 8, 128),
            ENV(Fog.HistoryWeight, "Volumetric fog", "History weight", nullptr, .01f, 0, .99f, "%.2f"),
            ENV(Fog.Noise, "Volumetric fog", "Density noise", nullptr),
            ENV(Fog.FollowWind, "Volumetric fog", "Follow wind", nullptr),
            ENV(Fog.NoiseScale, "Volumetric fog", "Noise scale", nullptr, .01f, .0001f, 100, "%.3f"),
            ENV(Fog.NoiseAmount, "Volumetric fog", "Noise amount", nullptr, .01f, 0, 1, "%.3f"),
            ENV(Fog.NoiseScroll, "Volumetric fog", "Noise scroll", nullptr),
            ENV(AmbientOcclusion.Enabled, "Ambient Occlusion", "Enabled", nullptr),
            ENV(AmbientOcclusion.FullResolution, "Ambient Occlusion", "Full resolution", nullptr),
            ENV(AmbientOcclusion.BentNormals, "Ambient Occlusion", "Bent normals", nullptr),
            ENV(AmbientOcclusion.Method, "Ambient Occlusion", "Method", "Screen space\0Ray traced\0"),
            ENV(AmbientOcclusion.RayRadius, "Ambient Occlusion", "Ray radius", nullptr, .01f, .01f, 100, "%.2f m"),
            ENV(AmbientOcclusion.RayCount, "Ambient Occlusion", "Rays per pixel", nullptr, 1, 1, 32),
            ENV(AmbientOcclusion.DenoiserStrength, "Ambient Occlusion", "Denoiser strength", nullptr, .01f, 0, 1, "%.2f"),
            ENV(AmbientOcclusion.Slices, "Ambient Occlusion", "Slices", nullptr, 1, 1, 16),
            ENV(AmbientOcclusion.Steps, "Ambient Occlusion", "Steps", nullptr, 1, 1, 32),
            ENV(AmbientOcclusion.Radius, "Ambient Occlusion", "Radius", nullptr, .01f, .01f, 100, "%.2f m"),
            ENV(AmbientOcclusion.Intensity, "Ambient Occlusion", "Intensity", nullptr, .01f, 0, 4, "%.2f"),
            ENV(AmbientOcclusion.Power, "Ambient Occlusion", "Power", nullptr, .01f, .01f, 8, "%.2f"),
            ENV(AmbientOcclusion.Falloff, "Ambient Occlusion", "Falloff", nullptr, .01f, .01f, 1, "%.2f"),
            ENV(AmbientOcclusion.Thickness, "Ambient Occlusion", "Thickness", nullptr, .01f, 0, 1, "%.2f"),
            ENV(GlobalIllumination.Method, "Global illumination", "Method", "None\0Ray traced\0"),
            ENV(GlobalIllumination.CameraCascades, "Global illumination", "Camera cascades", nullptr, 1, 1, 4),
            ENV(GlobalIllumination.CameraVolume, "Global illumination", "Camera volume", nullptr),
            ENV(GlobalIllumination.Bounces, "Global illumination", "Bounces", nullptr),
            ENV(GlobalIllumination.CameraVolumeSpacing, "Global illumination", "Camera volume spacing", nullptr, .01f, .001f, 1000, "%.3f"),
            ENV(GlobalIllumination.Hysteresis, "Global illumination", "Hysteresis", nullptr, .001f, 0, 1, "%.3f"),
            ENV(GlobalIllumination.CameraVolumeProbes, "Global illumination", "Camera volume probes", nullptr, 1, 1, 2048),
            ENV(GlobalIllumination.RaysPerProbe, "Global illumination", "Rays per probe", nullptr, 1, 64, 512),
            ENV(GlobalIllumination.ProbeUpdateBudget, "Global illumination", "Probe update budget", nullptr, 1, 0, 32768),
            ENV(GlobalIllumination.MaxHitLights, "Global illumination", "Max hit lights", nullptr, 1, 0, 64),
            ENV(Reflections.Method, "Reflections", "Method", "Screen space\0Ray traced\0None\0"),
            ENV(Reflections.MaxRoughness, "Reflections", "Max roughness", nullptr, .01f, 0, 1, "%.2f"),
            ENV(Reflections.HalfResolution, "Reflections", "Half resolution", nullptr),
            ENV(Reflections.MaxRayDistance, "Reflections", "Max ray distance", nullptr, .1f, .01f, 100000, "%.2f m"),
            ENV(Reflections.SamplesPerPixel, "Reflections", "Samples per pixel", nullptr, 1, 1, 4),
            ENV(Reflections.ScreenSpaceFirst, "Reflections", "Screen space first", nullptr),
            ENV(ScreenSpaceReflections.Enabled, "Screen-space trace", "Enabled", nullptr),
            ENV(ScreenSpaceReflections.HalfResolution, "Screen-space trace", "Half resolution", nullptr),
            ENV(ScreenSpaceReflections.MaxSteps, "Screen-space trace", "Max steps", nullptr, 1, 8, 512),
            ENV(ScreenSpaceReflections.MaxRoughness, "Screen-space trace", "Max roughness", nullptr, .01f, 0, 1, "%.2f"),
            ENV(ScreenSpaceReflections.Thickness, "Screen-space trace", "Thickness", nullptr, .01f, .001f, 10, "%.3f m"),
            ENV(ScreenSpaceReflections.Intensity, "Screen-space trace", "Intensity", nullptr, .01f, 0, 4, "%.2f"),
        };
#undef ENV
#undef POST
#undef PARAM
        return parameters;
    }

    void VolumeProfileData::Blend(PostProcessSettings& post, EnvironmentSettings& env, float weight) const
    {
        const auto& registry = VolumeParameters();
        for (const auto& [index, value] : Overrides)
        {
            const auto& p = registry.at(index);
            if (!p.Blendable)
            {
                if (weight >= .5f)
                    p.Write(post, env, value);
                continue;
            }
            std::visit([&](const auto& target) {
                using T = std::decay_t<decltype(target)>;
                if constexpr (Continuous<T>)
                    p.Write(post, env, glm::mix(std::get<T>(p.Read(post, env)), target, weight));
            }, value);
        }
    }

    void VolumeProfileData::Validate()
    {
        PostProcessSettings post;
        EnvironmentSettings env;
        Blend(post, env, 1);
        post = post.Validated();
        env.Validate();
        for (auto& [index, value] : Overrides)
            value = VolumeParameters()[index].Read(post, env);
    }

    std::variant<VolumeProfileData, AssetError> ParseVolumeProfile(const std::string& text, bool warnUnknown)
    {
        try
        {
            auto root = YAML::Load(text);
            if (!root.IsMap())
                throw std::invalid_argument("Expected a volume profile mapping");
            VolumeProfileData data;
            const auto& params = VolumeParameters();
            for (const auto& item : root)
            {
                auto id = item.first.as<std::string>();
                const auto& n = item.second;
                auto it = std::find_if(params.begin(), params.end(), [&](auto& p) { return id == p.ID; });
                if (it == params.end())
                {
                    data.Unknown[id] = YAML::Dump(n);
                    continue;
                }
                auto value = it->Read({}, {});
                std::visit([&](auto& v) {
                    using T = std::decay_t<decltype(v)>;
                    if constexpr (std::is_same_v<T, AssetID>)
                        v = n.Scalar().empty() ? AssetID{} : AssetID::FromString(n.Scalar());
                    else if constexpr (std::is_arithmetic_v<T>)
                        v = n.as<T>();
                    else
                    {
                        if (!n.IsSequence() || n.size() != v.length())
                            throw std::invalid_argument(id);
                        for (int i = 0; i < v.length(); ++i)
                            v[i] = n[i].as<typename T::value_type>();
                    }
                }, value);
                if (it->Choices)
                {
                    int count = 0;
                    for (auto c = it->Choices; *c; c += strlen(c) + 1)
                        ++count;
                    if (std::get<int>(value) < 0 || std::get<int>(value) >= count)
                        throw std::invalid_argument(id);
                }
                data.Overrides[it - params.begin()] = value;
            }
            if (warnUnknown && !data.Unknown.empty() && Log::GetCoreLogger())
                CORE_WARN("Ignoring unknown volume parameters starting with {}", data.Unknown.begin()->first);
            data.Validate();
            return data;
        }
        catch (const std::exception& e)
        {
            return AssetError {AssetErrorCode::InvalidData, e.what()};
        }
    }

    std::string SerializeVolumeProfile(const VolumeProfileData& data)
    {
        YAML::Node root(YAML::NodeType::Map);
        for (const auto& [index, value] : data.Overrides)
        {
            auto n = root[VolumeParameters().at(index).ID];
            std::visit([&](const auto& v) {
                using T = std::decay_t<decltype(v)>;
                if constexpr (std::is_same_v<T, AssetID>)
                    n = v.IsValid() ? v.ToString() : "";
                else if constexpr (std::is_arithmetic_v<T>)
                    n = v;
                else
                    for (int i = 0; i < v.length(); ++i)
                        n.push_back(v[i]);
            }, value);
        }
        for (const auto& [id, value] : data.Unknown)
            root[id] = YAML::Load(value);
        return YAML::Dump(root);
    }

    float VolumeComponent::EffectiveWeight(const glm::mat4& transform, glm::vec3 position) const
    {
        if (!Enabled)
            return 0;
        float weight = std::clamp(Weight, 0.f, 1.f);
        if (Shape == VolumeShape::Global)
            return weight;
        const auto offset = position - glm::vec3(transform[3]);
        float distance = 0;
        if (Shape == VolumeShape::Sphere)
            distance = glm::length(offset) - Radius;
        else
        {
            glm::vec3 excess;
            for (int i = 0; i < 3; ++i)
            {
                glm::vec3 axis(transform[i]);
                float scale = glm::length(axis);
                if (scale <= 0)
                    return 0;
                excess[i] = std::abs(glm::dot(axis / scale, offset)) - HalfExtents[i] * scale;
            }
            distance = glm::length(glm::max(excess, glm::vec3(0)));
        }
        if (distance <= 0)
            return weight;
        return distance < BlendDistance ? weight * (1 - distance / BlendDistance) : 0;
    }

    void RenderWorld::ResolveVolumes(RenderView& view) const
    {
        if (!view.UseWorldEnvironment || !view.UseVolumes || !m_Scene || !GetAssetManager())
            return;
        const auto& registry = m_Scene->m_Registry;
        auto volumes = registry.view<const VolumeComponent>();
        if (volumes.empty())
            return;
        struct Contribution
        {
            float Priority, Weight;
            uint64_t ID;
            Ref<const VolumeProfileAsset> Profile;
        };
        std::vector<Contribution> active;
        active.reserve(volumes.size());
        // A missing optional profile must not make the entire frame incomplete.
        AssetLoadRequests optional;
        AssetRequestScope requests(GetAssetManager(), optional);
        for (auto handle : volumes)
        {
            const auto& v = volumes.get<const VolumeComponent>(handle);
            Entity entity {handle, m_Scene};
            if (!v.Enabled || !v.Profile.IsValid() || !m_Scene->IsEntityActive(entity))
                continue;
            float weight = v.EffectiveWeight(v.Shape == VolumeShape::Global ? glm::mat4(1) :
                                             m_Scene->GetWorldTransform(entity), view.Scene.sceneCamera.Position);
            if (weight <= 0)
                continue;
            auto status = GetAssetManager()->Request<VolumeProfileAsset>(v.Profile);
            if (status.Asset)
                active.push_back({v.Priority, weight, entity.GetUUID(), status.Asset});
            else if (status.Error && Log::GetCoreLogger() && MissingProfiles.insert(v.Profile).second)
                CORE_WARN("Missing volume profile {}", v.Profile.ToString());
        }
        if (active.empty())
            return;
        std::sort(active.begin(), active.end(), [](const auto& a, const auto& b) {
            return std::tie(a.Priority, a.ID) < std::tie(b.Priority, b.ID);
        });
        for (const auto& v : active)
            v.Profile->GetData().Blend(view.Scene.PostProcess, view.Environment, v.Weight);
        view.Scene.PostProcess = view.Scene.PostProcess.Validated();
        view.Environment.Validate();
        // Extract resolved focus against the unblended scene. Re-evaluate the target
        // with the same camera precedence after changing the lens settings.
        if (view.ExtractWorld)
        {
            view.ResolvedFocusDistance.reset();
            view.ResolvedFocusDistance = view.GetPostProcessSettings().DepthOfField.ResolveFocusDistance(
                *m_Scene, view.Scene.sceneCamera.viewMatrix);
        }
    }
} // namespace Kans
