#include "kspch.h"
#include "SceneSerializer.h"
#include <algorithm>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include "Kans3D/Scene/Components/SortingOrder.h"
#include <cmath>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Renderer/Camera/PictureYaml.h"
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Scene/Environment/FogFields.h"
#include "Kans3D/Scene/Environment/LightFields.h"
#include "SceneAssetReferences.h"
#include "SceneSnapshot.h"
#include "SceneComponentYaml.h"

namespace Kans
{
    using namespace SceneYaml;

    namespace SceneYaml
    {
        YAML::Node EncodeFog(const FogSettings& authored)
        {
            const auto f = authored.Validated();
            YAML::Node n;
            VisitFogFields([&](const char* key, auto member, const char*) {
                const auto& value = f.*member;
                using T = std::decay_t<decltype(value)>;
                if constexpr (std::is_same_v<T, glm::vec3>)
                    n[key] = Vector(value, 3);
                else
                {
                    if constexpr (std::is_same_v<T, float>)
                        if (member == &FogSettings::StartDistance && value == 0)
                            return;
                    n[key] = value;
                }
            });
            return n;
        }
        FogSettings DecodeFog(const YAML::Node& n)
        {
            FogSettings f;
            f.GridPixelSize = 8;
            size_t count = 0;
            VisitFogFields([&](const char* key, auto member, const char*) {
                if (!n[key])
                    return;
                ++count;
                using T = std::decay_t<decltype(f.*member)>;
                if constexpr (std::is_same_v<T, glm::vec3>)
                    f.*member = Vec3(n[key]);
                else if constexpr (std::is_same_v<T, float>)
                    f.*member = Number(n[key]);
                else
                    f.*member = n[key].as<T>();
            });
            Require(n.IsMap() && n.size() == count, "Duplicate/unknown fog field");
            return f.Validated();
        }

        YAML::Node EncodeContactShadows(const ContactShadowSettings& settings)
        {
            auto       s = settings.Validated();
            YAML::Node n;
            n["Enabled"]   = s.Enabled;
            n["Length"]    = s.Length;
            n["Thickness"] = s.Thickness;
            return n;
        }
        ContactShadowSettings DecodeContactShadows(const YAML::Node& n)
        {
            ContactShadowSettings s;
            if (!n)
                return s;
            Keys(n, {"Enabled", "Length", "Thickness"});
            if (n["Enabled"])
                s.Enabled = n["Enabled"].as<bool>();
            if (n["Length"])
                s.Length = Number(n["Length"]);
            if (n["Thickness"])
                s.Thickness = Number(n["Thickness"]);
            return s.Validated();
        }
        std::string ReadMethod(const YAML::Node& node, const char* field,
                               std::initializer_list<const char*> choices)
        {
            const auto value = node.IsScalar() ? node.Scalar() : YAML::Dump(node);
            std::string allowed;
            for (auto choice : choices)
            {
                if (value == choice)
                    return value;
                if (!allowed.empty())
                    allowed += ", ";
                allowed += choice;
            }
            throw std::runtime_error(std::string(field) + ".Method '" + value + "' must be one of " + allowed);
        }

        YAML::Node EncodeShadows(const ShadowSettings& settings)
        {
            const auto s = settings.Validated();
            YAML::Node n;
            n["Enabled"]       = s.Enabled;
            n["Resolution"]    = s.Resolution;
            n["ConstantBias"]  = s.ConstantBias;
            n["SlopeBias"]     = s.SlopeBias;
            n["NormalOffset"]  = s.NormalOffset;
            n["Filter"]        = uint32_t(s.Filter);
            n["Method"] = s.Method == ShadowMethod::RayTraced ? "RayTraced" : "ShadowMap";
            n["AngularRadius"] = s.AngularRadius;
            n["SourceRadius"]  = s.SourceRadius;
            n["Cascades"]      = s.Cascades;
            n["Lambda"]        = s.Lambda;
            n["MaxDistance"]   = s.MaxDistance;
            n["Blend"]         = s.Blend;
            return n;
        }
        ShadowSettings DecodeShadows(const YAML::Node& n, ShadowSettings s = {})
        {
            s.Method = ShadowMethod::ShadowMap;
            if (!n)
                return s;
            Keys(n,
                 {"Enabled",
                  "Resolution",
                  "ConstantBias",
                  "SlopeBias",
                  "NormalOffset",
                  "Filter",
                  "Method",
                  "AngularRadius",
                  "SourceRadius",
                  "Cascades",
                  "Lambda",
                  "MaxDistance",
                  "Blend"});
            if (n["Enabled"])
                s.Enabled = n["Enabled"].as<bool>();
            if (n["Resolution"])
                s.Resolution = SceneIndex(n["Resolution"]);
            if (n["ConstantBias"])
                s.ConstantBias = Number(n["ConstantBias"]);
            if (n["SlopeBias"])
                s.SlopeBias = Number(n["SlopeBias"]);
            if (n["NormalOffset"])
                s.NormalOffset = Number(n["NormalOffset"]);
            if (n["Filter"])
                s.Filter = static_cast<ShadowFilter>(SceneIndex(n["Filter"]));
            if (n["Method"])
            {
                auto method = ReadMethod(n["Method"], "Shadows", {"ShadowMap", "RayTraced"});
                if (method == "RayTraced")
                    s.Method = ShadowMethod::RayTraced;
            }
            if (n["AngularRadius"])
                s.AngularRadius = Number(n["AngularRadius"]);
            if (n["SourceRadius"])
                s.SourceRadius = Number(n["SourceRadius"]);
            if (n["Cascades"])
                s.Cascades = SceneIndex(n["Cascades"]);
            if (n["Lambda"])
                s.Lambda = Number(n["Lambda"]);
            if (n["MaxDistance"])
                s.MaxDistance = Number(n["MaxDistance"]);
            if (n["Blend"])
                s.Blend = Number(n["Blend"]);
            return s.Validated();
        }

        YAML::Node EncodeRegion(const VolumeComponent& p)
        {
            YAML::Node n;
            if (p.Profile.IsValid())
                n["Profile"] = p.Profile.ToString();
            n["Shape"] = int(p.Shape);
            if (p.CaptureOcclusion || p.CaptureResolution != 512 || p.CaptureDirection != glm::vec3(0,-1,0))
            {
                n["CaptureOcclusion"] = p.CaptureOcclusion;
                n["CaptureResolution"] = p.CaptureResolution;
                n["CaptureDirection"] = Vector(p.CaptureDirection, 3);
            }
            for (int i = 0; i < 3; ++i)
                n["HalfExtents"].push_back(p.HalfExtents[i]);
            n["Radius"] = p.Radius;
            n["BlendDistance"] = p.BlendDistance;
            n["Priority"] = p.Priority;
            n["Weight"] = p.Weight;
            n["Enabled"] = p.Enabled;
            return n;
        }

        VolumeComponent DecodeRegion(const YAML::Node& n)
        {
            Keys(n, {"Profile", "Shape", "HalfExtents", "Radius", "BlendDistance", "Priority", "Weight", "Enabled",
                     "CaptureOcclusion", "CaptureResolution", "CaptureDirection"});
            VolumeComponent p;
            p.CaptureOcclusion = n["CaptureOcclusion"].as<bool>(false);
            p.CaptureResolution = std::clamp(n["CaptureResolution"].as<int>(512), 16, 2048);
            if (n["CaptureDirection"])
                p.CaptureDirection = Vec3(n["CaptureDirection"]);
            if (n["Profile"])
                p.Profile = Identity(n["Profile"]);
            p.Shape = VolumeShape(n["Shape"].as<int>());
            Require(p.Shape >= VolumeShape::Global && p.Shape <= VolumeShape::Sphere, "Invalid volume shape");
            for (int i = 0; i < 3; ++i)
                p.HalfExtents[i] = Number(n["HalfExtents"][i]);
            p.Radius = Number(n["Radius"]);
            p.BlendDistance = Number(n["BlendDistance"]);
            p.Priority = Number(n["Priority"]);
            p.Weight = std::clamp(Number(n["Weight"]), 0.f, 1.f);
            p.Enabled = n["Enabled"].as<bool>();
            return p;
        }

        YAML::Node EncodeVolume(const IrradianceVolumeComponent& p)
        {
            YAML::Node value;
            value["Extents"] = Vector(p.Extents, 3);
            value["Mode"] = int(p.Mode);
            value["ProbeSpacing"] = p.ProbeSpacing;
            value["BlendDistance"] = p.BlendDistance;
            value["Importance"] = p.Importance;
            value["Intensity"] = p.Intensity;
            value["NormalBias"] = p.NormalBias;
            value["ViewBias"] = p.ViewBias;
            value["SHOrder"] = int(p.SHOrder);
            value["CaptureResolution"] = p.CaptureResolution;
            value["ValidityThreshold"] = p.ValidityThreshold;
            value["Baked"] = IdentityText(p.Baked);
            value["BakeSignature"] = p.BakeSignature;
            return value;
        }
        IrradianceVolumeComponent DecodeVolume(const YAML::Node& value)
        {
            Keys(value, {"Mode", "Extents", "ProbeSpacing", "BlendDistance", "Importance", "Intensity", "NormalBias", "ViewBias", "SHOrder", "CaptureResolution", "ValidityThreshold", "Baked", "BakeSignature"});
            IrradianceVolumeComponent p;
            p.Mode = IrradianceVolumeMode(value["Mode"].as<int>(0));
            Require(p.Mode == IrradianceVolumeMode::Baked || p.Mode == IrradianceVolumeMode::Realtime,
                    "Invalid irradiance volume mode");
            if (value["Extents"]) p.Extents = Vec3(value["Extents"]);
            if (value["ProbeSpacing"]) p.ProbeSpacing = Number(value["ProbeSpacing"]);
            if (value["BlendDistance"]) p.BlendDistance = Number(value["BlendDistance"]);
            if (value["Importance"]) p.Importance = value["Importance"].as<int>();
            if (value["Intensity"]) p.Intensity = Number(value["Intensity"]);
            if (value["NormalBias"]) p.NormalBias = Number(value["NormalBias"]);
            if (value["ViewBias"]) p.ViewBias = Number(value["ViewBias"]);
            if (value["SHOrder"]) p.SHOrder = IrradianceOrder(value["SHOrder"].as<int>());
            if (value["CaptureResolution"]) p.CaptureResolution = value["CaptureResolution"].as<uint32_t>();
            if (value["ValidityThreshold"]) p.ValidityThreshold = Number(value["ValidityThreshold"]);
            if (value["Baked"]) p.Baked = Identity(value["Baked"]);
            if (value["BakeSignature"]) p.BakeSignature = value["BakeSignature"].as<uint64_t>();
            Require(glm::all(glm::greaterThan(p.Extents, glm::vec3(0))) && p.ProbeSpacing > 0 &&
                    p.BlendDistance >= 0 && p.NormalBias >= 0 && p.ViewBias >= 0 && p.Intensity >= 0 &&
                    p.ValidityThreshold >= 0 && p.ValidityThreshold <= 1 &&
                    (p.SHOrder == IrradianceOrder::L1 || p.SHOrder == IrradianceOrder::L2) &&
                    (p.CaptureResolution == 16 || p.CaptureResolution == 32 || p.CaptureResolution == 64),
                    "Invalid irradiance volume");
            return p;
        }

        YAML::Node EncodeProbe(const ReflectionProbeComponent& p)
        {
            YAML::Node value;
            value["Mode"] = int(p.Mode);
            value["Shape"] = int(p.Shape);
            value["Extents"] = Vector(p.Extents, 3);
            value["Radius"] = p.Radius;
            value["BlendDistance"] = p.BlendDistance;
            value["BoxProjection"] = p.BoxProjection;
            value["SeparateProjection"] = p.SeparateProjection;
            value["ProjectionExtents"] = Vector(p.ProjectionExtents, 3);
            value["ProjectionOffset"] = Vector(p.ProjectionOffset, 3);
            value["CaptureOffset"] = Vector(p.CaptureOffset, 3);
            value["Importance"] = p.Importance;
            value["Intensity"] = p.Intensity;
            value["Resolution"] = p.Resolution;
            value["CaptureNearClip"] = p.CaptureNearClip;
            value["RefreshMode"] = int(p.RefreshMode);
            value["TimeSlicing"] = p.TimeSlicing;
            value["Custom"] = IdentityText(p.Custom);
            value["Baked"] = IdentityText(p.Baked);
            value["BakeSignature"] = p.BakeSignature;
            return value;
        }

        ReflectionProbeComponent DecodeProbe(const YAML::Node& value)
        {
            Keys(value, {"Mode", "Shape", "Extents", "Radius", "BlendDistance", "BoxProjection", "SeparateProjection", "ProjectionExtents", "ProjectionOffset", "CaptureOffset", "Importance", "Intensity", "Resolution", "CaptureNearClip", "RefreshMode", "TimeSlicing", "Custom", "Baked", "BakeSignature"});
            ReflectionProbeComponent p;
            if (value["Mode"]) p.Mode = ReflectionProbeMode(value["Mode"].as<int>());
            if (value["Shape"]) p.Shape = ReflectionProbeShape(value["Shape"].as<int>());
            if (value["Extents"]) p.Extents = Vec3(value["Extents"]);
            if (value["Radius"]) p.Radius = Number(value["Radius"]);
            if (value["BlendDistance"]) p.BlendDistance = Number(value["BlendDistance"]);
            if (value["BoxProjection"]) p.BoxProjection = value["BoxProjection"].as<bool>();
            if (value["SeparateProjection"]) p.SeparateProjection = value["SeparateProjection"].as<bool>();
            if (value["ProjectionExtents"]) p.ProjectionExtents = Vec3(value["ProjectionExtents"]);
            if (value["ProjectionOffset"]) p.ProjectionOffset = Vec3(value["ProjectionOffset"]);
            if (value["CaptureOffset"]) p.CaptureOffset = Vec3(value["CaptureOffset"]);
            if (value["Importance"]) p.Importance = value["Importance"].as<int>();
            if (value["Intensity"]) p.Intensity = Number(value["Intensity"]);
            if (value["Resolution"]) p.Resolution = value["Resolution"].as<uint32_t>();
            if (value["CaptureNearClip"]) p.CaptureNearClip = Number(value["CaptureNearClip"]);
            if (value["RefreshMode"]) p.RefreshMode = ProbeRefreshMode(value["RefreshMode"].as<int>());
            if (value["TimeSlicing"]) p.TimeSlicing = value["TimeSlicing"].as<bool>();
            if (value["Custom"]) p.Custom = Identity(value["Custom"]);
            if (value["Baked"]) p.Baked = Identity(value["Baked"]);
            if (value["BakeSignature"]) p.BakeSignature = value["BakeSignature"].as<uint64_t>();
            Require(unsigned(p.Mode) <= 2 && unsigned(p.Shape) <= 1 && unsigned(p.RefreshMode) <= 2 &&
                    p.Radius > 0 && p.BlendDistance >= 0 && p.CaptureNearClip > 0 &&
                    glm::all(glm::greaterThan(p.Extents, glm::vec3(0))) &&
                    glm::all(glm::greaterThan(p.ProjectionExtents, glm::vec3(0))) &&
                    (p.Resolution == 64 || p.Resolution == 128 || p.Resolution == 256 || p.Resolution == 512),
                    "Invalid reflection probe");
            return p;
        }

        static YAML::Node EncodeBloom(const BloomSettings& settings)
        {
            // Validate before clamping so a corrupt camera cannot silently persist NaNs.
            Require(std::isfinite(settings.Threshold) && std::isfinite(settings.Knee) &&
                        std::isfinite(settings.Clamp) && std::isfinite(settings.Intensity) &&
                        std::isfinite(settings.Scatter) && std::isfinite(settings.DirtIntensity),
                    "Non-finite Scene bloom");
            Vector(settings.Tint, 3);
            const auto b = settings.Validated();
            YAML::Node node;
            node["Enabled"]              = b.Enabled;
            node["Threshold"]            = b.Threshold;
            node["Knee"]                 = b.Knee;
            node["Clamp"]                = b.Clamp;
            node["Intensity"]            = b.Intensity;
            node["Scatter"]              = b.Scatter;
            node["Tint"]                 = Vector(b.Tint, 3);
            node["HighQualityFiltering"] = b.HighQualityFiltering;
            node["Mode"]                 = b.Mode == BloomSettings::EnergyConserving ? "EnergyConserving" : "Additive";
            node["DirtTexture"]          = IdentityText(b.DirtTexture);
            if (b.AnamorphicRatio != 0)
                node["AnamorphicRatio"] = b.AnamorphicRatio;
            node["DirtIntensity"] = b.DirtIntensity;
            return node;
        }
        BloomSettings DecodeBloom(const YAML::Node& node)
        {
            Keys(node,
                 {"Enabled",
                  "Threshold",
                  "Knee",
                  "Clamp",
                  "Intensity",
                  "Scatter",
                  "Tint",
                  "HighQualityFiltering",
                  "Mode",
                  "DirtTexture",
                  "AnamorphicRatio",
                  "DirtIntensity"});
            BloomSettings b;
            if (node["AnamorphicRatio"])
                b.AnamorphicRatio = Number(node["AnamorphicRatio"]);
            if (node["Enabled"])
                b.Enabled = node["Enabled"].as<bool>();
            if (node["Threshold"])
                b.Threshold = Number(node["Threshold"]);
            if (node["Knee"])
                b.Knee = Number(node["Knee"]);
            if (node["Clamp"])
                b.Clamp = Number(node["Clamp"]);
            if (node["Intensity"])
                b.Intensity = Number(node["Intensity"]);
            if (node["Scatter"])
                b.Scatter = Number(node["Scatter"]);
            if (node["Tint"])
                b.Tint = Vec3(node["Tint"]);
            if (node["HighQualityFiltering"])
                b.HighQualityFiltering = node["HighQualityFiltering"].as<bool>();
            if (node["Mode"])
            {
                auto mode = Text(node["Mode"]);
                Require(mode == "Additive" || mode == "EnergyConserving", "Invalid Scene bloom mode");
                b.Mode = mode == "Additive" ? BloomSettings::Additive : BloomSettings::EnergyConserving;
            }
            if (node["DirtTexture"])
                b.DirtTexture = Identity(node["DirtTexture"]);
            if (node["DirtIntensity"])
                b.DirtIntensity = Number(node["DirtIntensity"]);
            return b.Validated();
        }
        YAML::Node EncodePostProcess(const PostProcessSettings& input, bool expanded = false)
        {
            const auto settings = input.Validated();
            Require(std::isfinite(input.Exposure) && std::isfinite(input.FilterSize) &&
                        uint32_t(input.ToneMapping) <= uint32_t(ToneMappingMode::AgXGolden),
                    "Invalid post-process settings");
            YAML::Node node;
            node["Exposure"]["Mode"] = settings.Exposure.Mode == ExposureMode::Manual         ? "Manual" :
                                       settings.Exposure.Mode == ExposureMode::PhysicalCamera ? "PhysicalCamera" :
                                                                                                "Automatic";
            node["Exposure"]["ManualEV100"]    = settings.Exposure.ManualEV100;
            node["Exposure"]["Compensation"]   = settings.Exposure.Compensation;
            node["Exposure"]["Aperture"]       = settings.Exposure.Camera.Aperture;
            node["Exposure"]["FocalLengthMm"]  = settings.Exposure.Camera.FocalLengthMm;
            node["Exposure"]["SensorHeightMm"] = settings.Exposure.Camera.SensorHeightMm;
            if (expanded || !(settings.DepthOfField == DepthOfFieldSettings {}))
            {
                const auto& d      = settings.DepthOfField;
                auto        n      = node["DepthOfField"];
                n["Mode"]          = d.Mode == DepthOfFieldMode::Off      ? "Off" :
                                     d.Mode == DepthOfFieldMode::Physical ? "Physical" :
                                                                            "Manual";
                n["FocusTarget"]   = d.FocusTarget;
                n["FocusDistance"] = d.FocusDistance;
                n["NearFocus"]     = d.NearFocus;
                n["FarFocus"]      = d.FarFocus;
                n["NearBlend"]     = d.NearBlend;
                n["FarBlend"]      = d.FarBlend;
                n["MaxCoCPercent"] = d.MaxCoCPercent;
                n["BokehStrength"] = d.BokehStrength;
                n["Samples"]       = d.Samples;
            }
            node["Exposure"]["ShutterSeconds"] = settings.Exposure.Camera.ShutterSeconds;
            node["Exposure"]["ISO"]            = settings.Exposure.Camera.ISO;
            if (expanded || settings.Exposure.Mode == ExposureMode::Automatic ||
                !(settings.Exposure.Automatic == AutoExposureSettings {}))
            {
                node["Exposure"]["Automatic"]["HistogramMinEV"] = settings.Exposure.Automatic.HistogramMinEV;
                node["Exposure"]["Automatic"]["HistogramMaxEV"] = settings.Exposure.Automatic.HistogramMaxEV;
                node["Exposure"]["Automatic"]["LowPercentile"]  = settings.Exposure.Automatic.LowPercentile;
                node["Exposure"]["Automatic"]["HighPercentile"] = settings.Exposure.Automatic.HighPercentile;
                node["Exposure"]["Automatic"]["CentreWeight"]   = settings.Exposure.Automatic.CentreWeight;
                node["Exposure"]["Automatic"]["MinEV"]          = settings.Exposure.Automatic.MinEV;
                node["Exposure"]["Automatic"]["MaxEV"]          = settings.Exposure.Automatic.MaxEV;
                node["Exposure"]["Automatic"]["SpeedUp"]        = settings.Exposure.Automatic.SpeedUp;
                node["Exposure"]["Automatic"]["SpeedDown"]      = settings.Exposure.Automatic.SpeedDown;
            }
            for (const auto& entry : settings.Materials)
            {
                YAML::Node material;
                material["Material"] = IdentityText(entry.Material);
                if (!entry.Enabled)
                    material["Enabled"] = false;
                node["Materials"].push_back(material);
            }
            if (expanded || !(settings.Temporal == TemporalReconstructionSettings {}))
            {
                node["Temporal"]["Sharpness"]           = settings.Temporal.Sharpness;
                node["Temporal"]["ReactiveScale"]       = settings.Temporal.ReactiveScale;
                node["Temporal"]["ReactiveThreshold"]   = settings.Temporal.ReactiveThreshold;
                node["Temporal"]["ReactiveBinaryValue"] = settings.Temporal.ReactiveBinaryValue;
            }
            if (expanded || !(settings.ColorGrading == ColorGradingSettings {}))
            {
                auto        g    = node["ColorGrading"];
                const auto& c    = settings.ColorGrading;
                g["Temperature"] = c.Temperature;
                g["Tint"]        = c.Tint;
                g["Contrast"]    = c.Contrast;
                g["Saturation"]  = c.Saturation;
                for (int i = 0; i < 3; ++i)
                {
                    g["Lift"].push_back(c.Lift[i]);
                    g["Gamma"].push_back(c.Gamma[i]);
                    g["Gain"].push_back(c.Gain[i]);
                }
                if (expanded || c.LUT.IsValid())
                    g["LUT"] = IdentityText(c.LUT);
                g["Contribution"] = c.Contribution;
            }
            const LensSettings defaults;
            if (expanded || settings.Lens.Vignette.Intensity != defaults.Vignette.Intensity)
                node["Lens"]["Vignette"]["Intensity"] = settings.Lens.Vignette.Intensity;
            if (expanded || settings.Lens.Vignette.Smoothness != defaults.Vignette.Smoothness)
                node["Lens"]["Vignette"]["Smoothness"] = settings.Lens.Vignette.Smoothness;
            if (expanded || settings.Lens.Vignette.Roundness != defaults.Vignette.Roundness)
                node["Lens"]["Vignette"]["Roundness"] = settings.Lens.Vignette.Roundness;
            if (expanded || settings.Lens.Vignette.Center != defaults.Vignette.Center)
                node["Lens"]["Vignette"]["Center"] = Vector(settings.Lens.Vignette.Center, 2);
            if (expanded || settings.Lens.Vignette.Color != defaults.Vignette.Color)
                node["Lens"]["Vignette"]["Color"] = Vector(settings.Lens.Vignette.Color, 3);
            if (expanded || settings.Lens.ChromaticAberration.Intensity != defaults.ChromaticAberration.Intensity)
                node["Lens"]["ChromaticAberration"]["Intensity"] = settings.Lens.ChromaticAberration.Intensity;
            if (expanded || settings.Lens.ChromaticAberration.Samples != defaults.ChromaticAberration.Samples)
                node["Lens"]["ChromaticAberration"]["Samples"] = settings.Lens.ChromaticAberration.Samples;
            if (expanded || settings.Lens.FilmGrain.Intensity != defaults.FilmGrain.Intensity)
                node["Lens"]["FilmGrain"]["Intensity"] = settings.Lens.FilmGrain.Intensity;
            if (expanded || settings.Lens.FilmGrain.Response != defaults.FilmGrain.Response)
                node["Lens"]["FilmGrain"]["Response"] = settings.Lens.FilmGrain.Response;
            if (expanded || settings.Lens.FilmGrain.Size != defaults.FilmGrain.Size)
                node["Lens"]["FilmGrain"]["Size"] = settings.Lens.FilmGrain.Size;
            if (expanded || settings.Lens.Halation.Intensity != defaults.Halation.Intensity)
                node["Lens"]["Halation"]["Intensity"] = settings.Lens.Halation.Intensity;
            if (expanded || settings.Lens.Halation.Threshold != defaults.Halation.Threshold)
                node["Lens"]["Halation"]["Threshold"] = settings.Lens.Halation.Threshold;
            if (expanded || settings.Lens.Halation.Radius != defaults.Halation.Radius)
                node["Lens"]["Halation"]["Radius"] = settings.Lens.Halation.Radius;
            if (expanded || settings.Lens.Halation.Tint != defaults.Halation.Tint)
                node["Lens"]["Halation"]["Tint"] = Vector(settings.Lens.Halation.Tint, 3);
            node["Bloom"]       = EncodeBloom(input.Bloom);
            const char* modes[] = {"ACES", "Standard", "AgX", "PBRNeutral", "AgXPunchy", "AgXGolden"};
            node["Tonemapping"] = modes[uint32_t(settings.ToneMapping)];
            if (expanded || settings.FilterSize != 0)
                node["FilterSize"] = settings.FilterSize;
            return node;
        }
        PostProcessSettings DecodePostProcess(const YAML::Node& node)
        {
            Keys(node,
                 {"Exposure",
                  "Lens",
                  "Bloom",
                  "Tonemapping",
                  "FilterSize",
                  "Materials",
                  "Temporal",
                  "ColorGrading",
                  "DepthOfField"});
            PostProcessSettings settings;
            if (auto lens = node["Lens"])
            {
                Keys(lens, {"Vignette", "ChromaticAberration", "FilmGrain", "Halation"});
                if (auto n = lens["Vignette"])
                {
                    Keys(n, {"Intensity", "Smoothness", "Roundness", "Center", "Color"});
                    if (n["Intensity"])
                        settings.Lens.Vignette.Intensity = Number(n["Intensity"]);
                    if (n["Smoothness"])
                        settings.Lens.Vignette.Smoothness = Number(n["Smoothness"]);
                    if (n["Roundness"])
                        settings.Lens.Vignette.Roundness = Number(n["Roundness"]);
                    if (n["Center"])
                        settings.Lens.Vignette.Center = UIVec2(n["Center"], settings.Lens.Vignette.Center);
                    if (n["Color"])
                        settings.Lens.Vignette.Color = Vec3(n["Color"]);
                }
                if (auto n = lens["ChromaticAberration"])
                {
                    Keys(n, {"Intensity", "Samples"});
                    if (n["Intensity"])
                        settings.Lens.ChromaticAberration.Intensity = Number(n["Intensity"]);
                    if (n["Samples"])
                        settings.Lens.ChromaticAberration.Samples = n["Samples"].as<int>();
                }
                if (auto n = lens["FilmGrain"])
                {
                    Keys(n, {"Intensity", "Response", "Size"});
                    if (n["Intensity"])
                        settings.Lens.FilmGrain.Intensity = Number(n["Intensity"]);
                    if (n["Response"])
                        settings.Lens.FilmGrain.Response = Number(n["Response"]);
                    if (n["Size"])
                        settings.Lens.FilmGrain.Size = Number(n["Size"]);
                }
                if (auto n = lens["Halation"])
                {
                    Keys(n, {"Intensity", "Threshold", "Radius", "Tint"});
                    if (n["Intensity"])
                        settings.Lens.Halation.Intensity = Number(n["Intensity"]);
                    if (n["Threshold"])
                        settings.Lens.Halation.Threshold = Number(n["Threshold"]);
                    if (n["Radius"])
                        settings.Lens.Halation.Radius = Number(n["Radius"]);
                    if (n["Tint"])
                        settings.Lens.Halation.Tint = Vec3(n["Tint"]);
                }
            }
            if (auto n = node["DepthOfField"])
            {
                Keys(n,
                     {"Mode",
                      "FocusTarget",
                      "FocusDistance",
                      "NearFocus",
                      "FarFocus",
                      "NearBlend",
                      "FarBlend",
                      "MaxCoCPercent",
                      "BokehStrength",
                      "Samples"});
                auto& d = settings.DepthOfField;
                if (n["Mode"])
                {
                    auto mode = n["Mode"].as<std::string>();
                    Require(mode == "Off" || mode == "Physical" || mode == "Manual", "Invalid DoF mode");
                    d.Mode = mode == "Off"      ? DepthOfFieldMode::Off :
                             mode == "Physical" ? DepthOfFieldMode::Physical :
                                                  DepthOfFieldMode::Manual;
                }
                if (n["FocusTarget"])
                    d.FocusTarget = n["FocusTarget"].as<uint64_t>();
                if (n["Samples"])
                {
                    d.Samples = n["Samples"].as<uint32_t>();
                    Require(d.Samples == 32 || d.Samples == 64, "Invalid DoF samples");
                }
                if (n["FocusDistance"])
                    d.FocusDistance = Number(n["FocusDistance"]);
                if (n["NearFocus"])
                    d.NearFocus = Number(n["NearFocus"]);
                if (n["FarFocus"])
                    d.FarFocus = Number(n["FarFocus"]);
                if (n["NearBlend"])
                    d.NearBlend = Number(n["NearBlend"]);
                if (n["FarBlend"])
                    d.FarBlend = Number(n["FarBlend"]);
                if (n["MaxCoCPercent"])
                    d.MaxCoCPercent = Number(n["MaxCoCPercent"]);
                if (n["BokehStrength"])
                    d.BokehStrength = Number(n["BokehStrength"]);
            }
            if (node["Materials"])
            {
                const auto entries = node["Materials"];
                Require(entries.IsSequence() && entries.size() <= 65536, "Invalid post materials");
                for (const auto& entry : entries)
                {
                    Keys(entry, {"Material", "Enabled"});
                    const auto id = Identity(entry["Material"]);
                    Require(id.IsValid(), "Invalid post material identity");
                    settings.Materials.push_back({id, entry["Enabled"] ? entry["Enabled"].as<bool>() : true});
                }
            }
            if (const auto temporal = node["Temporal"])
            {
                Keys(temporal, {"Sharpness", "ReactiveScale", "ReactiveThreshold", "ReactiveBinaryValue"});
                if (temporal["Sharpness"])
                    settings.Temporal.Sharpness = Number(temporal["Sharpness"]);
                if (temporal["ReactiveScale"])
                    settings.Temporal.ReactiveScale = Number(temporal["ReactiveScale"]);
                if (temporal["ReactiveThreshold"])
                    settings.Temporal.ReactiveThreshold = Number(temporal["ReactiveThreshold"]);
                if (temporal["ReactiveBinaryValue"])
                    settings.Temporal.ReactiveBinaryValue = Number(temporal["ReactiveBinaryValue"]);
            }
            if (const auto g = node["ColorGrading"])
            {
                Keys(g,
                     {"Temperature", "Tint", "Contrast", "Saturation", "Lift", "Gamma", "Gain", "LUT", "Contribution"});
                auto& c = settings.ColorGrading;
                if (g["Temperature"])
                    c.Temperature = Number(g["Temperature"]);
                if (g["Tint"])
                    c.Tint = Number(g["Tint"]);
                if (g["Contrast"])
                    c.Contrast = Number(g["Contrast"]);
                if (g["Saturation"])
                    c.Saturation = Number(g["Saturation"]);
                if (g["Contribution"])
                    c.Contribution = Number(g["Contribution"]);
                for (auto pair : {std::make_pair("Lift", &c.Lift),
                                  std::make_pair("Gamma", &c.Gamma),
                                  std::make_pair("Gain", &c.Gain)})
                    if (const auto v = g[pair.first])
                    {
                        Require(v.IsSequence() && v.size() == 3, "Invalid grading wheel");
                        for (int i = 0; i < 3; ++i)
                            (*pair.second)[i] = Number(v[i]);
                    }
                if (g["LUT"])
                    c.LUT = Identity(g["LUT"]);
            }
            if (const auto exposure = node["Exposure"])
            {
                if (exposure.IsScalar())
                {
                    const auto legacy = Number(exposure);
                    settings.Exposure = std::clamp(legacy, .001f, 128.f);
                }
                else
                {
                    Keys(exposure,
                         {"Mode",
                          "ManualEV100",
                          "Compensation",
                          "Aperture",
                          "ShutterSeconds",
                          "ISO",
                          "Automatic",
                          "FocalLengthMm",
                          "SensorHeightMm"});
                    if (exposure["Mode"])
                    {
                        const auto mode = Text(exposure["Mode"]);
                        Require(mode == "Manual" || mode == "PhysicalCamera" || mode == "Automatic",
                                "Invalid exposure mode");
                        settings.Exposure.Mode = mode == "Manual"         ? ExposureMode::Manual :
                                                 mode == "PhysicalCamera" ? ExposureMode::PhysicalCamera :
                                                                            ExposureMode::Automatic;
                    }
                    if (const auto a = exposure["Automatic"])
                    {
                        Keys(a,
                             {"HistogramMinEV",
                              "HistogramMaxEV",
                              "LowPercentile",
                              "HighPercentile",
                              "CentreWeight",
                              "MinEV",
                              "MaxEV",
                              "SpeedUp",
                              "SpeedDown"});
                        if (a["HistogramMinEV"])
                            settings.Exposure.Automatic.HistogramMinEV = Number(a["HistogramMinEV"]);
                        if (a["HistogramMaxEV"])
                            settings.Exposure.Automatic.HistogramMaxEV = Number(a["HistogramMaxEV"]);
                        if (a["LowPercentile"])
                            settings.Exposure.Automatic.LowPercentile = Number(a["LowPercentile"]);
                        if (a["HighPercentile"])
                            settings.Exposure.Automatic.HighPercentile = Number(a["HighPercentile"]);
                        if (a["CentreWeight"])
                            settings.Exposure.Automatic.CentreWeight = Number(a["CentreWeight"]);
                        if (a["MinEV"])
                            settings.Exposure.Automatic.MinEV = Number(a["MinEV"]);
                        if (a["MaxEV"])
                            settings.Exposure.Automatic.MaxEV = Number(a["MaxEV"]);
                        if (a["SpeedUp"])
                            settings.Exposure.Automatic.SpeedUp = Number(a["SpeedUp"]);
                        if (a["SpeedDown"])
                            settings.Exposure.Automatic.SpeedDown = Number(a["SpeedDown"]);
                    }
                    if (exposure["ManualEV100"])
                        settings.Exposure.ManualEV100 = Number(exposure["ManualEV100"]);
                    if (exposure["Compensation"])
                        settings.Exposure.Compensation = Number(exposure["Compensation"]);
                    if (exposure["FocalLengthMm"])
                        settings.Exposure.Camera.FocalLengthMm = Number(exposure["FocalLengthMm"]);
                    if (exposure["SensorHeightMm"])
                        settings.Exposure.Camera.SensorHeightMm = Number(exposure["SensorHeightMm"]);
                    if (exposure["Aperture"])
                        settings.Exposure.Camera.Aperture = Number(exposure["Aperture"]);
                    if (exposure["ShutterSeconds"])
                        settings.Exposure.Camera.ShutterSeconds = Number(exposure["ShutterSeconds"]);
                    if (exposure["ISO"])
                        settings.Exposure.Camera.ISO = Number(exposure["ISO"]);
                }
            }
            if (node["Bloom"])
                settings.Bloom = DecodeBloom(node["Bloom"]);
            if (node["FilterSize"])
                settings.FilterSize = Number(node["FilterSize"]);
            if (node["Tonemapping"])
            {
                const auto mode = node["Tonemapping"].as<std::string>();
                Require(mode == "ACES" || mode == "Standard" || mode == "AgX" || mode == "PBRNeutral" ||
                            mode == "AgXPunchy" || mode == "AgXGolden",
                        "Invalid tonemapping mode");
                settings.ToneMapping = mode == "ACES"       ? ToneMappingMode::ACES :
                                       mode == "Standard"   ? ToneMappingMode::Standard :
                                       mode == "AgX"        ? ToneMappingMode::AgX :
                                       mode == "PBRNeutral" ? ToneMappingMode::PBRNeutral :
                                       mode == "AgXPunchy"  ? ToneMappingMode::AgXPunchy :
                                                              ToneMappingMode::AgXGolden;
            }
            return settings.Validated();
        }

        void ValidateCamera(SceneCamera& camera)
        {
            Require(std::isfinite(static_cast<const Camera&>(camera).GetExposure()),
                    "Invalid CameraComponent.Exposure");
            Require(std::isfinite(camera.GetAspectRatio()) && camera.GetAspectRatio() > 0,
                    "Invalid CameraComponent.AspectRatio");
            Require(std::isfinite(camera.GetPerspectiveVerticalFOV()) && camera.GetPerspectiveVerticalFOV() > 0 &&
                        camera.GetPerspectiveVerticalFOV() < 180,
                    "Invalid CameraComponent.PerspectiveFOV");
            Require(std::isfinite(camera.GetPerspectiveNearClip()) && camera.GetPerspectiveNearClip() > 0,
                    "Invalid CameraComponent.PerspectiveNearClip");
            Require(std::isfinite(camera.GetPerspectiveFarClip()) &&
                        camera.GetPerspectiveFarClip() > camera.GetPerspectiveNearClip(),
                    "CameraComponent.PerspectiveFarClip must exceed PerspectiveNearClip");
            Require(std::isfinite(camera.GetOrthographicSize()) && camera.GetOrthographicSize() > 0,
                    "Invalid CameraComponent.OrthographicSize");
            Require(std::isfinite(camera.GetOrthographicNearClip()), "Invalid CameraComponent.OrthographicNearClip");
            Require(std::isfinite(camera.GetOrthographicFarClip()) &&
                        camera.GetOrthographicFarClip() > camera.GetOrthographicNearClip(),
                    "CameraComponent.OrthographicFarClip must exceed OrthographicNearClip");
            Require(camera.GetProjectionType() == SceneCamera::ProjectionType::Perspective ||
                        camera.GetProjectionType() == SceneCamera::ProjectionType::Orthographic,
                    "Invalid CameraComponent.ProjectionType");
        }
    } // namespace SceneYaml
} // namespace Kans
