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
        J&                                                             Result;
    };
    struct Codec
    {
        // Parse and write with the same codec used by the panel.
        std::string (*Snapshot)(const std::string&);
        YAML::Node (*Create)(const Access&, const J&);
        void (*Validate)(const Access&, J&);
        void (*Preview)(const Access&, const std::string&, const J&, const J&, J&) = nullptr;
    };
    J                          Reference(const J& rows, const std::string& key, const std::string& type);
    const Codec&               Get(Kind kind);
    J                          Describe(Kind kind);
    std::optional<std::string> Apply(Kind, const Access&, const std::string&, const J&, const std::string&, J&);
    const Codec&               UICodec(Kind);
    J                          UIFields(const std::string& text);
    void                       PreviewUI(const Access&, const std::string&, const J&, const J&, J&);
    J                          CheckUIFile(const Access&, Kind, const std::string&, const std::string&, const J&, bool);
    std::string                EncodeUIFields(const YAML::Node&, const J&, const J&);
    void                       DescribeUI(Kind, J&);
    std::string                WidgetPath(const J&, const std::string&);
    void                       UpdateTriggers(J&, const std::string&, const std::string&);
    void                       UpdateWidgetReferences(const J&, J&);
    bool                       TransferWidget(J&, const std::string&, const J&);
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
