#include <charconv>
#include <set>
#include "Kans3D/Animation/Animation.h"
#include "Kans3D/Animation/AnimatorComponent.h"
#include "Kans3D/Animation/Retarget.h"
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Core/Utilities/YamlFields.h"
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Scene/Scene.h"
#include "ControllerEditing.h"

namespace Kans
{
    namespace
    {
        using J = nlohmann::json;

        void Check(bool ok, const std::string& message)
        {
            if (!ok)
                throw std::invalid_argument(message);
        }

        std::string Suggest(const std::string& name, const J& choices)
        {
            size_t      score = SIZE_MAX;
            std::string best;
            for (const auto& item : choices.items())
            {
                auto distance = YamlFields::Distance(name, item.key());
                if (distance < score)
                    score = distance, best = item.key();
            }
            return best.empty() ? "" : ". Did you mean " + best + "?";
        }

        // The controller codec owns the field names, optional fields and number precision.
        J Values(const YAML::Node& node, const std::string& key = "", const std::string& parent = "")
        {
            if (node.IsMap())
            {
                J value = J::object();
                for (const auto& item : node)
                {
                    auto field   = item.first.Scalar();
                    value[field] = Values(item.second, field, key);
                }
                return value;
            }
            if (node.IsSequence())
            {
                J value = J::array();
                for (const YAML::Node item : node)
                    value.push_back(Values(item, key, parent));
                return value;
            }
            static const std::set<std::string> strings {"name",
                                                        "joint",
                                                        "slot",
                                                        "clip",
                                                        "profile",
                                                        "root_motion_joint",
                                                        "strip_prefix",
                                                        "parameter",
                                                        "shape_key",
                                                        "payload",
                                                        "aim_child",
                                                        "root",
                                                        "middle",
                                                        "end",
                                                        "Clip",
                                                        "RootJoint",
                                                        "Foot",
                                                        "Heel",
                                                        "Toe"};
            if (parent == "mapping" || strings.count(key) || (key == "source" && parent == "inline_clip") ||
                ((key == "x" || key == "y") && parent == "motions"))
                return node.Scalar();
            const auto& text = node.Scalar();
            if (text == "true" || text == "false")
                return node.as<bool>();
            auto parsed = J::parse(text, nullptr, false);
            return parsed.is_number() ? parsed : J(text);
        }

        const J& Defaults()
        {
            static const J defaults = [] {
                auto graph = NewController();
                graph.Parameters.emplace_back();
                auto& motion = graph.Motions.front();
                motion.Children.emplace_back();
                motion.InlineClip.emplace();
                motion.InlineClip->Events.emplace_back();
                auto& layer = graph.Layers.front();
                layer.Mask.emplace_back();
                layer.ShapeKeyMask.emplace_back();
                layer.Transitions.emplace_back().Conditions.emplace_back();
                auto values = Values(EncodeControllerDraft(graph));
                J    result;
                for (auto key : {"parameters", "motions", "layers"})
                    result[key] = values.at(key).at(0);
                for (auto key : {"states", "transitions", "mask", "shape_key_mask"})
                {
                    result[key]           = result["layers"][key].at(0);
                    result["layers"][key] = J::array();
                }
                result["conditions"]                = result["transitions"]["conditions"].at(0);
                result["transitions"]["conditions"] = J::array();
                result["children"]                  = result["motions"]["children"].at(0);
                result["motions"]["children"]       = J::array();
                result["inline_clip"]               = result["motions"]["inline_clip"];
                result["motions"].erase("inline_clip");
                result["events"]                = result["inline_clip"]["events"].at(0);
                result["inline_clip"]["events"] = J::array();
                return result;
            }();
            return defaults;
        }

        void Complete(J& value, const std::string& group, const ControllerReference& resolve)
        {
            if (value.is_array())
            {
                for (auto& child : value)
                    Complete(child, group, resolve);
                return;
            }
            if (!value.is_object() || group == "mapping")
                return;
            if (Defaults().contains(group))
            {
                const auto& fields = Defaults().at(group);
                for (const auto& item : fields.items())
                    if (!value.contains(item.key()))
                        value[item.key()] = item.value();
            }
            if (group == "motions")
                for (auto key : {"clip", "profile"})
                    if (value.contains(key))
                    {
                        auto name = value.at(key).get<std::string>();
                        if (name.empty())
                            value[key] = AssetID {}.ToString();
                        else if (AssetID::FromString(name).ToString() != name)
                            value[key] = resolve(name, std::string(key) == "clip" ? "AnimationClip" : "RetargetProfile")
                                             .ToString();
                    }
            for (auto& item : value.items())
                Complete(item.value(), item.key(), resolve);
        }

        void CheckFields(const J& input, const J& output, const std::string& path)
        {
            if (input.is_array())
            {
                Check(output.is_array() && output.size() == input.size(), "Expected a list at " + path);
                for (size_t i = 0; i < input.size(); ++i)
                    CheckFields(input[i], output[i], path + "[" + std::to_string(i) + "]");
            }
            else if (input.is_object())
            {
                for (const auto& item : input.items())
                {
                    const auto& key = item.key();
                    if (!output.contains(key))
                    {
                        if ((key == "slot" && item.value() == "") ||
                            (key == "profile" && item.value() == AssetID {}.ToString()) ||
                            ((key == "expressions" || key == "two_bone_ik" || key == "look_at_ik") &&
                             item.value() == J::array()))
                            continue;
                        throw std::invalid_argument("Unknown field " + path + "." + key + Suggest(key, output));
                    }
                    CheckFields(item.value(), output.at(key), path + "." + key);
                }
            }
            else
                Check(input.type() == output.type() || (input.is_number() && output.is_number()),
                      path + " expects " + output.type_name());
        }

        struct Field
        {
            J*          Value;
            J*          Parent = nullptr;
            std::string Key;
            size_t      Index     = SIZE_MAX;
            size_t      Layer     = SIZE_MAX;
            size_t      Parameter = SIZE_MAX;
            size_t      Motion    = SIZE_MAX;
        };

        Field Find(J& graph, const std::string& path, bool writing)
        {
            Field field {&graph};
            if (path == "graph")
                return field;
            size_t start = 0;
            while (start < path.size())
            {
                auto end     = path.find_first_of(".[", start);
                field.Key    = path.substr(start, end - start);
                field.Parent = field.Value;
                field.Index  = SIZE_MAX;
                Check(field.Parent->is_object() && !field.Key.empty(), "Expected a field at " + path);
                if (!field.Parent->contains(field.Key) && !(writing && end == path.npos))
                    throw std::invalid_argument("Unknown field " + field.Key + Suggest(field.Key, *field.Parent));
                field.Value = &(*field.Parent)[field.Key];
                if (end != path.npos && path[end] == '[')
                {
                    auto close = path.find(']', end);
                    Check(close != path.npos, "Close the index with ] in " + path);
                    auto parsed = std::from_chars(path.data() + end + 1, path.data() + close, field.Index);
                    Check(parsed.ec == std::errc() && parsed.ptr == path.data() + close && field.Value->is_array() &&
                              field.Index < field.Value->size(),
                          "Choose an existing zero-based index at " + path + " (count " +
                              std::to_string(field.Value->size()) + ")");
                    if (field.Key == "parameters")
                        field.Parameter = field.Index;
                    if (field.Key == "motions")
                        field.Motion = field.Index;
                    if (field.Key == "layers")
                        field.Layer = field.Index;
                    field.Parent = field.Value;
                    field.Value  = &field.Value->at(field.Index);
                    end          = close + 1;
                }
                if (end == path.npos || end == path.size())
                    break;
                Check(path[end] == '.' && end + 1 < path.size(), "Use a path like layers[0].states[1].name");
                start = end + 1;
            }
            return field;
        }

        void Reorder(Field field, const J& args, J& graph)
        {
            auto& list = *field.Value;
            Check(list.is_array(), "Choose a list to reorder");
            auto index = [&](const J& value) {
                Check(value.is_number_integer() && value.get<uint64_t>() < list.size(),
                      "Choose a zero-based index in a list of " + std::to_string(list.size()));
                return value.get<size_t>();
            };
            const auto from = index(args.at("index")), to = index(args.at("to"));
            auto       moving = std::move(list[from]);
            list.erase(from);
            list.insert(list.begin() + to, std::move(moving));
            auto remap = [&](J& ref) {
                const auto i = ref.get<size_t>();
                if (i == from)
                    ref = to;
                else if (from < i && i <= to)
                    ref = i - 1;
                else if (to <= i && i < from)
                    ref = i + 1;
            };
            if (field.Key == "states")
            {
                auto& layer = graph.at("layers").at(field.Layer);
                remap(layer.at("entry"));
                for (auto& edge : layer.at("transitions"))
                {
                    if (edge.at("source") != -1)
                        remap(edge.at("source"));
                    remap(edge.at("target"));
                }
            }
            if (field.Key == "motions")
            {
                for (auto& layer : graph.at("layers"))
                    for (auto& state : layer.at("states"))
                        remap(state.at("motion"));
                for (auto& motion : list)
                    for (auto& child : motion.at("children"))
                        remap(child.at("motion"));
            }
        }

        // The runtime graph is flat. Compile local entry, edges and any-state transitions
        // into that representation, keeping qualified state names for read and simulation.
        void ExpandMachines(J& layer)
        {
            if (!layer.contains("machines"))
                return;
            J    states = J::array(), transitions = J::array();
            auto expand = [&](auto& visit, const J& machine, const std::string& prefix) -> size_t {
                size_t                                           offset  = states.size();
                J                                                entries = J::object();
                std::map<std::string, std::pair<size_t, size_t>> groups;
                if (!prefix.empty())
                    for (const auto& item : machine.items())
                        Check(item.key() == "name" || item.key() == "entry" || item.key() == "states" ||
                                  item.key() == "machines" || item.key() == "transitions",
                              "Unknown field " + prefix + item.key() +
                                  ". Use name, entry, states, machines or transitions");
                if (machine.contains("states"))
                    for (auto state : machine.at("states"))
                    {
                        auto name     = state.at("name").get<std::string>();
                        entries[name] = states.size();
                        state["name"] = prefix + name;
                        states.push_back(std::move(state));
                    }
                const auto count = states.size() - offset;
                if (machine.contains("machines"))
                {
                    Check(machine.at("machines").is_array(), "Use a list of machines");
                    for (const auto& child : machine.at("machines"))
                    {
                        const auto name = child.at("name").get<std::string>();
                        Check(!name.empty() && !entries.contains(name), "Choose a unique machine name in " + prefix);
                        const auto start = states.size();
                        entries[name]    = visit(visit, child, prefix + name + "/");
                        groups.emplace(name, std::make_pair(start, states.size()));
                    }
                }
                auto index = [&](const J& value) -> size_t {
                    if (value.is_string())
                    {
                        auto key = value.get<std::string>();
                        if (!entries.contains(key))
                            throw std::invalid_argument("Unknown state or machine " + prefix + key +
                                                        Suggest(key, entries));
                        return entries.at(key).get<size_t>();
                    }
                    Check(value.is_number_integer() && value.get<size_t>() < count,
                          "Choose a local state index or machine name in " + prefix);
                    return offset + value.get<size_t>();
                };
                if (machine.contains("transitions"))
                    for (auto edge : machine.at("transitions"))
                    {
                        edge["target"]    = index(edge.at("target"));
                        const auto source = edge.value("source", J(-1));
                        auto       group  = source.is_string() ? groups.find(source.get<std::string>()) : groups.end();
                        if (group != groups.end() || (source == -1 && !prefix.empty()))
                        {
                            const auto range =
                                group == groups.end() ? std::make_pair(offset, states.size()) : group->second;
                            for (auto i = range.first; i < range.second; ++i)
                            {
                                edge["source"] = i;
                                transitions.push_back(edge);
                            }
                            continue;
                        }
                        if (source != -1)
                            edge["source"] = index(source);
                        transitions.push_back(std::move(edge));
                    }
                return index(machine.contains("entry") ? machine.at("entry") : J(0));
            };
            layer["entry"]       = expand(expand, layer, "");
            layer["states"]      = std::move(states);
            layer["transitions"] = std::move(transitions);
            layer.erase("machines");
        }

        // Report the offending reference before codec validation reduces it to "invalid graph".
        void CheckReferences(const AnimationControllerData& graph)
        {
            J names = J::object();
            for (const auto& param : graph.Parameters)
            {
                Check(!param.Name.empty() && !names.contains(param.Name),
                      "Choose a unique, nonempty parameter name. Got '" + param.Name + "'");
                names[param.Name] = true;
            }
            auto parameter = [&](const std::string& key) {
                if (!names.contains(key))
                    throw std::invalid_argument("Unknown parameter '" + key + "'. Add it to parameters" +
                                                Suggest(key, names));
            };
            for (size_t i = 0; i < graph.Motions.size(); ++i)
            {
                const auto& motion = graph.Motions[i];
                if (motion.Type == AnimationMotionType::Clip)
                    continue;
                const auto path = "motions[" + std::to_string(i) + "]";
                parameter(motion.ParameterX);
                if (motion.Type == AnimationMotionType::Blend2D)
                    parameter(motion.ParameterY);
                Check(!motion.Children.empty(), path + " needs at least one blend child");
                for (const auto& child : motion.Children)
                    Check(child.Motion < graph.Motions.size() && child.Motion != i,
                          path + " must reference another existing motion");
            }
            for (const auto& layer : graph.Layers)
            {
                Check(layer.EntryState < layer.States.size(), "Choose an existing entry state in " + layer.Name);
                for (const auto& state : layer.States)
                    Check(state.Motion < graph.Motions.size(), "Choose an existing motion for " + state.Name);
                for (const auto& edge : layer.Transitions)
                {
                    Check(edge.Source >= -1 && edge.Source < int64_t(layer.States.size()) &&
                              edge.Target < layer.States.size(),
                          "Choose state indices in " + layer.Name + ". Source -1 means any state");
                    for (const auto& condition : edge.Conditions)
                        parameter(condition.Parameter);
                }
            }
        }

        void CheckGraph(const AnimationControllerData& graph, J& issues)
        {
            for (const auto& layer : graph.Layers)
            {
                std::vector<std::vector<uint32_t>> edges(layer.States.size());
                std::vector<uint32_t>              pending {layer.EntryState};
                for (size_t i = 0; i < layer.Transitions.size(); ++i)
                {
                    const auto& t = layer.Transitions[i];
                    if (t.Conditions.empty())
                        issues.push_back(
                            {{"code", "no_condition"},
                             {"layer", layer.Name},
                             {"transition", i},
                             {"message", "Transition to " + layer.States[t.Target].Name + " has no condition"}});
                    if (t.Source == -1)
                        pending.push_back(t.Target);
                    else
                        edges[t.Source].push_back(t.Target);
                }
                std::vector<bool> reached(layer.States.size());
                while (!pending.empty())
                {
                    auto i = pending.back();
                    pending.pop_back();
                    if (!reached[i])
                    {
                        reached[i] = true;
                        pending.insert(pending.end(), edges[i].begin(), edges[i].end());
                    }
                }
                for (size_t i = 0; i < reached.size(); ++i)
                    if (!reached[i])
                        issues.push_back(
                            {{"code", "unreachable"},
                             {"layer", layer.Name},
                             {"state", layer.States[i].Name},
                             {"message",
                              "No path from entry to " + layer.States[i].Name + ". Add a transition or change entry"}});
            }
        }

        template<class T>
        Ref<const T> Load(AssetManager* assets, AssetID id)
        {
            Check(assets != nullptr, "Open a project to load " + id.ToString());
            auto loaded = assets->Load<T>(id);
            if (auto* error = std::get_if<AssetError>(&loaded))
                throw std::invalid_argument(id.ToString() + ". " + error->Message);
            return std::get<Ref<const T>>(loaded);
        }

        void Parameters(Animator& player, const AnimationControllerData& graph, const J& values)
        {
            Check(values.is_object(), "Use a parameter name and value for each change");
            J names = J::object();
            for (size_t i = 0; i < graph.Parameters.size(); ++i)
                names[graph.Parameters[i].Name] = i;
            for (const auto& item : values.items())
            {
                const auto& name = item.key();
                const auto& v    = item.value();
                if (!names.contains(name))
                    throw std::invalid_argument("Unknown parameter " + name + Suggest(name, names));
                const auto& param = graph.Parameters.at(names.at(name).get<size_t>());
                const bool  flag =
                    param.Type == AnimationParameterType::Bool || param.Type == AnimationParameterType::Trigger;
                if (flag)
                    Check(v.is_boolean(), "Use true or false for " + name);
                else if (param.Type == AnimationParameterType::Int)
                    Check(v.is_number_integer() && v.get<double>() >= INT_MIN && v.get<double>() <= INT_MAX,
                          "Use a 32-bit integer for " + name);
                else
                    Check(v.is_number() && std::isfinite(v.get<float>()), "Use a finite float for " + name);
                Check(SetAnimatorParameter(player, param, flag ? double(v.get<bool>()) : v.get<double>()),
                      "Cannot set animator parameter " + name);
            }
        }

        J Sample(Animator& player, const AnimationControllerData& graph, const J& samples)
        {
            Check(samples.is_array() && !samples.empty(),
                  "Provide samples with time in seconds and optional parameters");
            J      rows     = J::array();
            double previous = 0;
            for (const auto& sample : samples)
            {
                Check(sample.contains("time") && sample.at("time").is_number(), "Each sample needs a time in seconds");
                double time = sample.at("time").get<double>();
                Check(std::isfinite(time) && time >= previous, "Use nonnegative sample times in increasing order");
                if (sample.contains("parameters"))
                    Parameters(player, graph, sample.at("parameters"));
                J events = J::array(), layers = J::array();
                player.Advance(time - previous, [&](const AnimationEventOccurrence& event) {
                    events.push_back(ControllerEvent(event));
                });
                previous = time;
                layers   = ControllerLayers(player, graph);
                rows.push_back({{"time", time}, {"layers", std::move(layers)}, {"events", std::move(events)}});
            }
            return rows;
        }

        void Evaluate(const AnimationControllerData& graph,
                      AssetManager*                  assets,
                      const ControllerReference&     resolve,
                      const J&                       args,
                      J&                             result,
                      bool                           simulate)
        {
            J issues = J::array();
            CheckGraph(graph, issues);
            Scene scene;
            scene.SetPrefabAssetManager(assets);
            auto  entity               = scene.CreateEntity("Controller");
            auto& component            = entity.AddComponent<AnimatorComponent>();
            component.InlineController = graph;
            bool ready                 = true;
            for (const auto& motion : graph.Motions)
            {
                if (!motion.Clip.IsValid() || motion.InlineClip || motion.Type != AnimationMotionType::Clip)
                    continue;
                try
                {
                    component.ClipSources[motion.Clip] = Load<AnimationClipAsset>(assets, motion.Clip);
                }
                catch (const std::exception& e)
                {
                    issues.push_back({{"code", "unknown_clip"},
                                      {"clip", motion.Clip.ToString()},
                                      {"message", std::string("Choose an imported AnimationClip. ") + e.what()}});
                    ready = false;
                }
            }
            if (args.contains("skeleton"))
            {
                try
                {
                    component.Skeleton       = resolve(args.at("skeleton").get<std::string>(), "Skeleton");
                    component.SkeletonSource = Load<SkeletonAsset>(assets, component.Skeleton);
                    const auto& skeleton     = component.SkeletonSource->GetData();
                    J           names        = J::object();
                    for (const auto& joint : skeleton.Joints)
                        names[joint.Name] = true;
                    for (const auto& layer : graph.Layers)
                        for (const auto& mask : layer.Mask)
                            if (skeleton.FindJoint(mask.Joint) < 0)
                                throw std::invalid_argument("Unknown or ambiguous joint " + mask.Joint + " in " +
                                                            layer.Name + ". Use a joint path" +
                                                            Suggest(mask.Joint, names));
                    for (const auto& motion : graph.Motions)
                    {
                        if (motion.RetargetProfile.IsValid())
                        {
                            const auto profile = Load<RetargetProfileAsset>(assets, motion.RetargetProfile);
                            Check(profile->GetData().Target.Skeleton == component.Skeleton,
                                  "Choose a retarget profile for skeleton " + component.Skeleton.ToString());
                            continue;
                        }
                        if (motion.Type != AnimationMotionType::Clip)
                            continue;
                        const auto* clip = motion.InlineClip ? &*motion.InlineClip :
                                           component.ClipSources.count(motion.Clip) ?
                                                               &component.ClipSources.at(motion.Clip)->GetData() :
                                                               nullptr;
                        if (!clip || (clip->Tracks.empty() && clip->MorphTracks.empty()))
                            continue;
                        const auto binding = BindAnimationClip(skeleton, *clip, motion.Mapping);
                        auto       bound   = [](const auto& tracks) {
                            return std::any_of(tracks.begin(), tracks.end(), [](int track) { return track >= 0; });
                        };
                        Check(bound(binding.JointTracks) || bound(binding.MorphTracks),
                              "No tracks in " + clip->Name +
                                  " match this skeleton. Choose a compatible rig or retarget profile");
                    }
                }
                catch (const std::exception& e)
                {
                    issues.push_back({{"code", "wrong_skeleton"}, {"message", e.what()}});
                    ready = false;
                }
            }
            else
            {
                // A graph-only preview needs channel names for mask binding, but samples no rendered pose.
                SkeletonData          skeleton;
                std::set<std::string> joints {"Root"}, keys;
                if (!graph.RootMotionJoint.empty())
                    joints.insert(graph.RootMotionJoint);
                for (const auto& layer : graph.Layers)
                {
                    for (const auto& mask : layer.Mask)
                        joints.insert(mask.Joint);
                    for (const auto& key : layer.ShapeKeyMask)
                        keys.insert(key.Name);
                }
                for (const auto& name : joints)
                    skeleton.Joints.push_back({name, name});
                for (const auto& name : keys)
                    skeleton.ShapeKeys.push_back({name});
                component.SkeletonSource = CreateRef<SkeletonAsset>(std::move(skeleton));
            }
            if (ready && !scene.PrepareAnimator(entity))
            {
                issues.push_back(
                    {{"code", "binding"},
                     {"message",
                      component.LastError ? component.LastError->Message :
                                            "Animator could not bind. Check the skeleton and clip products"}});
                ready = false;
            }
            if (simulate)
            {
                if (!ready)
                    throw std::invalid_argument(issues.back().at("message").get<std::string>());
                result["rows"] = Sample(*component.Player, graph, args.at("samples"));
            }
            result["valid"]  = ready;
            result["issues"] = std::move(issues);
        }
    } // namespace

    J ControllerEvent(const AnimationEventOccurrence& event)
    {
        return {{"name", event.Event->Name},
                {"payload", event.Event->Payload},
                {"layer", event.Layer},
                {"time", event.CrossingTime},
                {"cycle", event.Cycle}};
    }

    J ControllerLayers(const Animator& player, const AnimationControllerData& graph)
    {
        J layers = J::array();
        for (size_t i = 0; i < graph.Layers.size(); ++i)
        {
            const auto& layer   = graph.Layers[i];
            const auto& status  = player.GetLayers()[i];
            J           weights = J::array();
            auto        blend   = [&](auto& visit, uint32_t index, float weight) -> void {
                const auto& motion = graph.Motions[index];
                if (motion.Type == AnimationMotionType::Clip)
                {
                    weights.push_back({{"motion", index}, {"weight", weight}});
                    return;
                }
                std::vector<float> children;
                AnimationBlendWeights(motion,
                                      {float(player.GetParameter(motion.ParameterX).value_or(0)),
                                       float(player.GetParameter(motion.ParameterY).value_or(0))},
                                      children);
                for (size_t j = 0; j < children.size(); ++j)
                    if (children[j] > 0)
                        visit(visit, motion.Children[j].Motion, weight * children[j]);
            };
            const auto fade = status.Transitioning ? status.CrossfadeWeight() : 0.f;
            J          row  = {{"layer", layer.Name},
                               {"weight", layer.Weight},
                               {"state", layer.States[status.State].Name},
                               {"time", status.Time}};
            blend(blend, layer.States[status.State].Motion, 1 - fade);
            if (status.Transitioning)
            {
                row["target"] = layer.States[status.Target].Name;
                row["fade"]   = fade;
                blend(blend, layer.States[status.Target].Motion, fade);
            }
            row["weights"] = std::move(weights);
            layers.push_back(std::move(row));
        }
        return layers;
    }

    J DescribeController()
    {
        return {
            {"kind", "controller"},
            {"extension", ".animcontroller"},
            {"defaults", Defaults()},
            {"graph", Values(EncodeAnimationControllerNode(NewController()))},
            {"optional",
             {{"layers", {"slot"}},
              {"states", {"editor_x", "editor_y"}},
              {"motions", {"profile", "inline_clip"}},
              {"transitions", {"exit"}},
              {"graph", {"expressions", "two_bone_ik", "look_at_ik"}}}},
            {"references",
             "Use a path or product ID for clip and profile. Use -1 for any state. Enum values start at zero."},
            {"paths",
             "Use graph or indexed fields like layers[0].states[1].speed. Add to lists. References are zero-based."},
            {"parameters", {"float", "int", "bool", "trigger"}},
            {"motions", {"clip", "blend1D", "blend2D"}},
            {"modes", {"override", "additive"}},
            {"conditions", {"greater", "less", "equal", "notEqual", "if", "ifNot"}},
            {"interruption", {"none", "source", "destination", "both"}},
            {"simulation",
             "simulate with samples [{time,parameters}] and optional skeleton path or ID. Read "
             "AnimatorComponent.Playback and AnimatorComponent.Events for the last frame during Play."},
            {"machines",
             "Add layers[0].machines with name, local states, entry, transitions and optional machines. Compiles to "
             "qualified states. Target a machine by name to enter it."}};
    }

    std::optional<std::string> ControllerTool(const std::string&         op,
                                              const J&                   args,
                                              const std::string&         current,
                                              J&                         result,
                                              AssetManager*              assets,
                                              const ControllerReference& resolve)
    {
        if (op == "describe")
        {
            result = DescribeController();
            return {};
        }
        Check(op != "capture", "Use simulate for a controller or choose a material for capture");
        auto graph = ParseControllerSource(current);
        if (op == "validate" || op == "simulate")
        {
            Evaluate(graph, assets, resolve, args, result, op == "simulate");
            return {};
        }
        if (op == "save")
            return {};
        auto values = Values(EncodeAnimationControllerNode(graph));
        auto path   = args.value("path", "graph");
        Check(!path.empty(), "Choose graph or a field such as layers[0].name");
        auto field = Find(values, path, op == "write" || (op == "add" && path.find(".machines") != path.npos));
        if (op == "read")
        {
            result["value"] = *field.Value;
            return {};
        }
        if (op == "reorder")
            Reorder(field, args, values);
        else if (op == "remove")
        {
            Check(field.Parent != nullptr, "Remove a list item or optional field");
            if (field.Index != SIZE_MAX)
            {
                if (field.Key == "states" && field.Layer < graph.Layers.size())
                {
                    RemoveControllerState(graph, graph.Layers[field.Layer], int32_t(field.Index));
                    return ControllerSourceText(graph);
                }
                if (field.Key == "layers")
                {
                    RemoveControllerLayer(graph, field.Index);
                    return ControllerSourceText(graph);
                }
                if (field.Key == "children" && field.Motion < graph.Motions.size())
                {
                    std::vector<uint32_t> removed;
                    RemoveBlendChild(graph.Motions[field.Motion], field.Index, removed);
                    RemoveOrphanMotions(graph, std::move(removed));
                    return ControllerSourceText(graph);
                }
                if (field.Key == "motions")
                {
                    auto count = graph.Motions.size();
                    RemoveOrphanMotions(graph, {uint32_t(field.Index)});
                    Check(graph.Motions.size() != count,
                          "Motion is still in use. Change its states or blend children first");
                    return ControllerSourceText(graph);
                }
                field.Parent->erase(field.Index);
            }
            else
            {
                Check(!Defaults().contains(field.Key) || field.Key == "inline_clip",
                      "Remove an indexed item like layers[0].states[1]");
                field.Parent->erase(field.Key);
            }
        }
        else if (op == "add")
        {
            if (field.Key == "machines" && field.Value->is_null())
                *field.Value = J::array();
            Check(field.Value->is_array(), "Choose a list to append to, such as layers[0].states");
            field.Value->push_back(args.at("value"));
        }
        else
        {
            if (field.Parameter < graph.Parameters.size() && field.Key == "name")
            {
                RenameControllerParameter(graph, field.Parameter, args.at("value").get<std::string>());
                return ControllerSourceText(graph);
            }
            if (field.Key == "type" && field.Parameter < graph.Parameters.size())
            {
                const auto& type = args.at("value");
                Check(type.is_number_integer() && type.get<uint64_t>() <= 3,
                      "Parameter type must be 0 float, 1 int, 2 bool or 3 trigger");
                SetControllerParameterType(graph.Parameters[field.Parameter], AnimationParameterType(type.get<int>()));
                return ControllerSourceText(graph);
            }
            const bool motionField =
                field.Motion < graph.Motions.size() && field.Parent == &values.at("motions").at(field.Motion);
            if (motionField && field.Key == "type")
            {
                const auto& type = args.at("value");
                Check(type.is_number_integer() && type.get<uint64_t>() <= 2,
                      "Motion type must be 0 clip, 1 blend1D or 2 blend2D");
                std::vector<uint32_t> removed;
                SetControllerMotionType(graph.Motions[field.Motion], AnimationMotionType(type.get<int>()), removed);
                RemoveOrphanMotions(graph, std::move(removed));
                return ControllerSourceText(graph);
            }
            if (motionField && field.Key == "clip")
            {
                J motion = {{"clip", args.at("value")}};
                Complete(motion, "motions", resolve);
                SetMotionClip(graph.Motions[field.Motion], AssetID::FromString(motion.at("clip").get<std::string>()));
                return ControllerSourceText(graph);
            }
            if (motionField && field.Key == "inline_clip")
                (*field.Parent)["clip"] = AssetID {}.ToString();
            *field.Value = args.at("value");
        }
        Check(values.is_object(), "Write graph as an object");
        const auto initial = Values(EncodeAnimationControllerNode(NewController()));
        for (const auto& item : initial.items())
            if (!values.contains(item.key()))
                values[item.key()] = item.value();
        for (auto& layer : values.at("layers"))
            ExpandMachines(layer);
        Complete(values, "graph", resolve);
        auto next = DecodeControllerDraft(YAML::Load(values.dump()));
        CheckReferences(next);
        CheckFields(values, Values(EncodeAnimationControllerNode(next)), "graph");
        return ControllerSourceText(next);
    }
} // namespace Kans
