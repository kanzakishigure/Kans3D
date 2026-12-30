#pragma once
#include "Kans3D/Animation/AnimationProduct.h"
#include "KansEditorCore/Assets/AssetDocuments.h"

namespace Kans
{
    using ControllerReference = std::function<AssetID(const std::string&, const std::string&)>;
    class Animator;
    void AssignController(AnimatorComponent& animator, AssetID controller);
    void SetMotionClip(AnimationMotion& motion, AssetID clip);
    void RemoveBlendChild(AnimationMotion& motion, size_t index, std::vector<uint32_t>& removed);
    struct AnimationEventOccurrence;
    nlohmann::json ControllerEvent(const AnimationEventOccurrence& event);
    bool           SetAnimatorParameter(Animator& player, const AnimationParameter& param, double value);
    void           ApplyAnimatorParameters(AnimatorComponent& animator, const std::map<std::string, double>& values);
    nlohmann::json ControllerLayers(const Animator& player, const AnimationControllerData& graph);
    nlohmann::json DescribeController();
    std::optional<std::string> ControllerTool(const std::string&         op,
                                              const nlohmann::json&      args,
                                              const std::string&         current,
                                              nlohmann::json&            result,
                                              AssetManager*              assets,
                                              const ControllerReference& resolve);
    AnimationControllerData    NewController();
    void RenameControllerParameter(AnimationControllerData& graph, size_t index, const std::string& name);
    void SetControllerParameterType(AnimationParameter& param, AnimationParameterType type);
    void SetControllerMotionType(AnimationMotion& motion, AnimationMotionType type, std::vector<uint32_t>& removed);
    void RemoveOrphanMotions(AnimationControllerData& data, std::vector<uint32_t> roots);
    void RemoveControllerState(AnimationControllerData& data, AnimationLayer& layer, int32_t removed);
    void RemoveControllerLayer(AnimationControllerData& controller, size_t layerIndex);
    void OpenControllerDocument(AssetDocument& doc, const std::filesystem::path& file);
} // namespace Kans
