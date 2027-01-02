#include "ControllerEditing.h"
#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include "Kans3D/Animation/AnimatorComponent.h"

namespace Kans
{
    void AssignController(AnimatorComponent& animator, AssetID controller)
    {
        animator.Controller = controller;
        animator.InlineController.reset();
    }

    void SetMotionClip(AnimationMotion& motion, AssetID clip)
    {
        motion.Clip = clip;
        motion.InlineClip.reset();
    }

    void RemoveBlendChild(AnimationMotion& motion, size_t index, std::vector<uint32_t>& removed)
    {
        removed.push_back(motion.Children.at(index).Motion);
        motion.Children.erase(motion.Children.begin() + long(index));
    }

    bool SetAnimatorParameter(Animator& player, const AnimationParameter& p, double value)
    {
        switch (p.Type)
        {
            case AnimationParameterType::Float:
                return player.SetFloat(p.Name, float(value));
            case AnimationParameterType::Int:
                return player.SetInt(p.Name, int(std::lround(value)));
            case AnimationParameterType::Bool:
                return player.SetBool(p.Name, value != 0);
            case AnimationParameterType::Trigger:
                return value != 0 ? player.SetTrigger(p.Name) : player.ResetTrigger(p.Name);
        }
        return false;
    }

    void ApplyAnimatorParameters(AnimatorComponent& animator, const std::map<std::string, double>& values)
    {
        if (animator.Player && animator.ControllerSource)
        {
            const auto& params = animator.ControllerSource->GetData().Parameters;
            for (const auto& param : params)
            {
                const auto found = values.find(param.Name);
                if (found == values.end())
                    continue;
                const double value = found->second;
                if (param.Type == AnimationParameterType::Int &&
                    (value < INT32_MIN || value > INT32_MAX || value != std::trunc(value)))
                    throw std::invalid_argument("Use a 32-bit integer for " + param.Name);
                if (param.Type == AnimationParameterType::Float && !std::isfinite(float(value)))
                    throw std::invalid_argument("Use a finite float for " + param.Name);
            }
            for (const auto& param : params)
            {
                const auto old  = animator.Parameters.find(param.Name);
                const auto next = values.find(param.Name);
                if (next != values.end() && (old == animator.Parameters.end() || old->second != next->second))
                    SetAnimatorParameter(*animator.Player, param, next->second);
                else if (next == values.end() && old != animator.Parameters.end())
                    SetAnimatorParameter(*animator.Player, param, param.Default);
            }
        }
        animator.Parameters = values;
    }

    AnimationControllerData NewController()
    {
        AnimationControllerData data;
        data.Motions.emplace_back();
        data.Layers.push_back({"Base"});
        data.Layers.front().States.push_back({"Rest", 0});
        return data;
    }

    void RenameControllerParameter(AnimationControllerData& graph, size_t index, const std::string& name)
    {
        auto& previous = graph.Parameters.at(index).Name;
        if (name.empty() || std::any_of(graph.Parameters.begin(), graph.Parameters.end(), [&](const auto& p) {
                return &p.Name != &previous && p.Name == name;
            }))
            throw std::invalid_argument("Kept '" + previous +
                                        "'. Choose a nonempty parameter name that is not already used.");
        if (!previous.empty())
        {
            for (auto& motion : graph.Motions)
            {
                if (motion.ParameterX == previous)
                    motion.ParameterX = name;
                if (motion.ParameterY == previous)
                    motion.ParameterY = name;
            }
            for (auto& layer : graph.Layers)
                for (auto& edge : layer.Transitions)
                    for (auto& condition : edge.Conditions)
                        if (condition.Parameter == previous)
                            condition.Parameter = name;
        }
        previous = name;
    }

    void SetControllerParameterType(AnimationParameter& param, AnimationParameterType type)
    {
        param.Type = type;
        if (type == AnimationParameterType::Int)
            param.Default = std::round(param.Default);
        else if (type == AnimationParameterType::Bool)
            param.Default = double(param.Default != 0);
        else if (type == AnimationParameterType::Trigger)
            param.Default = 0;
    }

    void SetControllerMotionType(AnimationMotion& motion, AnimationMotionType type, std::vector<uint32_t>& removed)
    {
        motion.Type = type;
        if (type == AnimationMotionType::Clip)
        {
            for (const auto& child : motion.Children)
                removed.push_back(child.Motion);
            motion.Children.clear();
        }
    }

    // The codec validates even unreachable trees. Remove the deleted roots and their children,
    // preserving references from other states, other trees and unrelated unused motions.
    void RemoveOrphanMotions(AnimationControllerData& data, std::vector<uint32_t> roots)
    {
        std::vector<size_t> references(data.Motions.size());
        for (const auto& layer : data.Layers)
            for (const auto& state : layer.States)
                ++references[state.Motion];
        for (const auto& motion : data.Motions)
            for (const auto& child : motion.Children)
                if (child.Motion < references.size())
                    ++references[child.Motion];
        std::vector<bool> removed(references.size());
        while (!roots.empty())
        {
            const auto index = roots.back();
            roots.pop_back();
            if (index >= references.size() || removed[index] || references[index])
                continue;
            removed[index] = true;
            for (const auto& child : data.Motions[index].Children)
                if (child.Motion < references.size() && !--references[child.Motion])
                    roots.push_back(child.Motion);
        }
        std::vector<uint32_t> remap(references.size());
        uint32_t              count = 0;
        for (size_t i = 0; i < data.Motions.size(); ++i)
            if (!removed[i])
            {
                if (count != i)
                    data.Motions[count] = std::move(data.Motions[i]);
                remap[i] = count++;
            }
        data.Motions.resize(count);
        for (auto& layer : data.Layers)
            for (auto& state : layer.States)
                state.Motion = remap[state.Motion];
        for (auto& motion : data.Motions)
            for (auto& child : motion.Children)
                if (child.Motion < remap.size())
                    child.Motion = remap[child.Motion];
    }

    void RemoveControllerState(AnimationControllerData& data, AnimationLayer& layer, int32_t removed)
    {
        const auto motion = layer.States[removed].Motion;
        layer.States.erase(layer.States.begin() + removed);
        RemoveOrphanMotions(data, {motion});
        for (auto it = layer.Transitions.begin(); it != layer.Transitions.end();)
            it =
                (it->Source == removed || int32_t(it->Target) == removed) ? layer.Transitions.erase(it) : std::next(it);
        for (auto& t : layer.Transitions)
        {
            if (t.Source > removed)
                --t.Source;
            if (int32_t(t.Target) > removed)
                --t.Target;
        }
        if (layer.EntryState > uint32_t(removed))
            --layer.EntryState;
        else if (layer.EntryState >= layer.States.size())
            layer.EntryState = layer.States.empty() ? 0 : uint32_t(layer.States.size() - 1);
    }

    void RemoveControllerLayer(AnimationControllerData& controller, size_t layerIndex)
    {
        std::vector<uint32_t> roots;
        for (const auto& state : controller.Layers.at(layerIndex).States)
            roots.push_back(state.Motion);
        controller.Layers.erase(controller.Layers.begin() + long(layerIndex));
        RemoveOrphanMotions(controller, std::move(roots));
    }
} // namespace Kans
