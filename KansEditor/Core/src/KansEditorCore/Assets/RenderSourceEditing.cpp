#include "Kans3D/Asset/Runtime/RenderTexture.h"
#include "Kans3D/Scene/Environment/VolumeProfile.h"
#include "AssetFields.h"
#include "SourceEditing.h"

namespace Kans::SourceEditing
{
    const Codec& RenderCodec(Kind kind)
    {
        static const Codec texture {
            [](const std::string& text) { return Checked(SerializeRenderTexture(Checked(ParseRenderTexture(text)))); },
            [](const Access&, const J&) { return YAML::Load(Checked(SerializeRenderTexture({}))); },
            [](const Access& access, J& model) {
                if (model.contains("Material") && model.at("Material") != "")
                    model["Material"] = access.Resolve(model.at("Material").get<std::string>(), "Material").ToString();
            }};
        static const Codec volume {
            [](const std::string& text) { return SerializeVolumeProfile(Checked(ParseVolumeProfile(text, false))); },
            [](const Access&, const J&) { return YAML::Node(YAML::NodeType::Map); },
            [](const Access& access, J& model) {
                for (const auto& parameter : VolumeParameters())
                    if (model.contains(parameter.ID) && parameter.Type == VolumeValue(AssetID {}).index() &&
                        model.at(parameter.ID) != "")
                        model[parameter.ID] =
                            access.Resolve(model.at(parameter.ID).get<std::string>(), "Texture").ToString();
            }};
        return kind == Kind::Volume ? volume : texture;
    }
} // namespace Kans::SourceEditing
