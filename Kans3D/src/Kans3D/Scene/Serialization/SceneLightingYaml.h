#pragma once
#include "SceneYamlValues.h"

namespace Kans
{
    namespace SceneYaml
    {
        YAML::Node EncodeFog(const FogSettings& authored);
        FogSettings DecodeFog(const YAML::Node& n);
        YAML::Node EncodeContactShadows(const ContactShadowSettings& settings);
        ContactShadowSettings DecodeContactShadows(const YAML::Node& n);
        std::string ReadMethod(const YAML::Node& node, const char* field,
                               std::initializer_list<const char*> choices);
        YAML::Node EncodeShadows(const ShadowSettings& settings);
        ShadowSettings DecodeShadows(const YAML::Node& n, ShadowSettings s = {});
        YAML::Node EncodeRegion(const VolumeComponent& p);
        VolumeComponent DecodeRegion(const YAML::Node& n);
        YAML::Node EncodeVolume(const IrradianceVolumeComponent& p);
        IrradianceVolumeComponent DecodeVolume(const YAML::Node& value);
        YAML::Node EncodeProbe(const ReflectionProbeComponent& p);
        ReflectionProbeComponent DecodeProbe(const YAML::Node& value);
        BloomSettings DecodeBloom(const YAML::Node& node);
        YAML::Node EncodePostProcess(const PostProcessSettings& input, bool expanded = false);
        PostProcessSettings DecodePostProcess(const YAML::Node& node);
        void ValidateCamera(SceneCamera& camera);
    } // namespace SceneYaml
} // namespace Kans
