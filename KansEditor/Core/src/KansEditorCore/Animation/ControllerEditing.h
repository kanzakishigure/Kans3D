#pragma once
#include "Kans3D/Core/Base/Api.h"
#include "Kans3D/Animation/AnimationProduct.h"
#include "KansEditorCore/Assets/AssetDocuments.h"

namespace Kans
{
    using ControllerReference = std::function<AssetID(const std::string&, const std::string&)>;
    class Animator;
    KANS_EDITOR_API void AssignController(AnimatorComponent& animator, AssetID controller);
    KANS_EDITOR_API void SetMotionClip(AnimationMotion& motion, AssetID clip);
    KANS_EDITOR_API void RemoveBlendChild(AnimationMotion& motion, size_t index, std::vector<uint32_t>& removed);
    struct AnimationEventOccurrence;
    nlohmann::json ControllerEvent(const AnimationEventOccurrence& event);
    KANS_EDITOR_API bool SetAnimatorParameter(Animator& player, const AnimationParameter& param, double value);
    void           ApplyAnimatorParameters(AnimatorComponent& animator, const std::map<std::string, double>& values);
    nlohmann::json ControllerLayers(const Animator& player, const AnimationControllerData& graph);
    nlohmann::json DescribeController();
    std::optional<std::string> ControllerTool(const std::string&         op,
                                              const nlohmann::json&      args,
                                              const std::string&         current,
                                              nlohmann::json&            result,
                                              AssetManager*              assets,
                                              const ControllerReference& resolve);
    KANS_EDITOR_API AnimationControllerData NewController();
    KANS_EDITOR_API void
    RenameControllerParameter(AnimationControllerData& graph, size_t index, const std::string& name);
    KANS_EDITOR_API void SetControllerParameterType(AnimationParameter& param, AnimationParameterType type);
    KANS_EDITOR_API void
    SetControllerMotionType(AnimationMotion& motion, AnimationMotionType type, std::vector<uint32_t>& removed);
    KANS_EDITOR_API void RemoveOrphanMotions(AnimationControllerData& data, std::vector<uint32_t> roots);
    KANS_EDITOR_API void RemoveControllerState(AnimationControllerData& data, AnimationLayer& layer, int32_t removed);
    KANS_EDITOR_API void RemoveControllerLayer(AnimationControllerData& controller, size_t layerIndex);
    KANS_EDITOR_API void OpenControllerDocument(AssetDocument& doc, const std::filesystem::path& file);
} // namespace Kans
