#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <filesystem>
#include <yaml-cpp/yaml.h>
#include "AnimationData.h"
namespace Kans
{
    struct AnimatorComponent;
    // Only for in-memory undo while a graph is incomplete. Source and product loads always validate.
    KANS_API YAML::Node              EncodeControllerDraft(const AnimationControllerData&);
    KANS_API AnimationControllerData DecodeControllerDraft(const YAML::Node&);
    KANS_API std::string ControllerSnapshot(const AnimationControllerData&);
    KANS_API std::string                              ControllerSourceText(const AnimationControllerData&);
    KANS_API AnimationControllerData                  ParseControllerSource(const std::string&);
    std::variant<AnimationControllerData, AssetError> ReadAnimationControllerSource(const std::filesystem::path&);
    std::variant<std::monostate, AssetError>
    WriteAnimationControllerSource(const std::filesystem::path&, const AnimationControllerData&);
    KANS_API std::variant<std::filesystem::path, AssetError>
    ExportInlineController(const AnimatorComponent&, const std::filesystem::path& directory, const std::string& stem);

    KANS_API YAML::Node                              EncodeActionNode(const ActionData&);
    KANS_API ActionData                              DecodeActionNode(const YAML::Node&);
    std::variant<std::vector<std::byte>, AssetError> EncodeActionProduct(const ActionData&);
    std::variant<ActionData, AssetError>             DecodeActionProduct(const std::byte*, size_t);
    KANS_API YAML::Node                              EncodeExpressionNode(const ExpressionData&);
    KANS_API ExpressionData                          DecodeExpressionNode(const YAML::Node&);
    std::variant<std::vector<std::byte>, AssetError> EncodeExpressionProduct(const ExpressionData&);
    std::variant<ExpressionData, AssetError>         DecodeExpressionProduct(const std::byte*, size_t);
    KANS_API YAML::Node     EncodeAnimationControllerNode(const AnimationControllerData&);
    AnimationControllerData DecodeAnimationControllerNode(const YAML::Node&); // Throws on malformed/invalid data.
    using AnimationProductBytes = std::variant<std::vector<std::byte>, AssetError>;
    KANS_API AnimationProductBytes EncodeSkeletonProduct(const SkeletonData&);
    KANS_API AnimationProductBytes EncodeAnimationClipProduct(const AnimationClipData&);
    // Compression is explicitly opt-in; inline controller authoring always uses the original YAML codec.
    std::variant<AnimationCompressionSettings, AssetError>
    ParseAnimationCompressionSettings(const std::map<std::string, std::string>&, const std::string& clipObjectKey = {});
    KANS_API AnimationProductBytes                    EncodeAnimationClipProduct(const AnimationClipData&,
                                                                                 const SkeletonData&,
                                                                                 const AnimationCompressionSettings&);
    AnimationProductBytes                             EncodeAnimationControllerProduct(const AnimationControllerData&);
    std::variant<SkeletonData, AssetError>            DecodeSkeletonProduct(const std::byte*, size_t);
    KANS_API std::variant<AnimationClipData, AssetError> DecodeAnimationClipProduct(const std::byte*, size_t);
    std::variant<AnimationControllerData, AssetError> DecodeAnimationControllerProduct(const std::byte*, size_t);
} // namespace Kans
