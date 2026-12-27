#pragma once
#include <yaml-cpp/yaml.h>
#include "Kans3D/Project/SourceTransaction.h"
#include "AssetDocuments.h"

namespace Kans::SourceEditing
{
    using J    = nlohmann::json;
    using Kind = EditableSource;
    struct Access
    {
        const std::filesystem::path&                                   File;
        AssetDocuments&                                                Tools;
        std::function<AssetID(const std::string&, const std::string&)> Resolve;
        std::function<std::string(AssetID, const std::string&)>        Source;
    };
    struct Codec
    {
        // Parse and write with the same codec used by the panel.
        std::string (*Snapshot)(const std::string&);
        YAML::Node (*Create)(const Access&, const J&);
        void (*Validate)(const Access&, J&);
        void (*Preview)(const Access&, const std::string&, const J&, const J&, J&) = nullptr;
    };
    const Codec&               Get(Kind kind);
    J                          Describe(Kind kind);
    std::optional<std::string> Apply(Kind, const Access&, const std::string&, const J&, const std::string&, J&);
    const Codec&               Effect(Kind);
    const Codec&               RenderCodec(Kind);
    const Codec&               CharacterCodec(Kind);
    const Codec&               AudioSourceCodec(Kind);
    template<class T>
    T Checked(std::variant<T, AssetError> value)
    {
        if (auto* error = std::get_if<AssetError>(&value))
            throw std::invalid_argument(error->Message);
        return std::get<T>(std::move(value));
    }
} // namespace Kans::SourceEditing
