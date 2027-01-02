#include "SourceEditing.h"
#include <set>
#include "Kans3D/Scene/Environment/VolumeProfile.h"
#include "Kans3D/UI/UIAsset.h"
#include "Kans3D/UI/UIPropertySchema.h"
#include "AssetFields.h"
#include "KansEditorCore/Audio/AudioMixerEditing.h"

namespace Kans::SourceEditing
{
    using AssetFields::Check;
    namespace
    {
        J Fields(const YAML::Node& node, const std::string& key = {}, bool ui = false, bool literal = false)
        {
            if (node.IsMap())
            {
                auto result = J::object();
                for (const auto& pair : node)
                {
                    const auto name = pair.first.as<std::string>();
                    result[name]    = Fields(pair.second, name, ui, literal || (ui && key == "Entries"));
                }
                return result;
            }
            if (node.IsSequence())
            {
                auto result = J::array();
                for (const YAML::Node& child : node)
                    result.push_back(Fields(child, key, ui, literal));
                return result;
            }
            if (!node.IsScalar())
                return nullptr;
            static const std::set<std::string> text {"Name",      "name",      "Guid",
                                                     "Title",     "Category",  "Description",
                                                     "Parameter", "Code",      "ResultNode",
                                                     "ResultPin", "From",      "To",
                                                     "Input",     "Output",    "Bus",
                                                     "Joint",     "Bone",      "Group",
                                                     "Label",     "Path",      "Tag",
                                                     "State",     "ParentBus", "Channel",
                                                     "Payload",   "Event",     "Marker",
                                                     "Slot",      "Next",      "Segment",
                                                     "Root",      "Pelvis",    "ConcurrencyGroup",
                                                     "SourceBus", "OutputBus"};
            const auto                         value = node.Scalar();
            if (ui)
            {
                const auto& schema = UIPropertySchema();
                const auto  found  = schema.find(key);
                if (literal || key == "Items" || key == "OnOpen" || key == "OnClose" || key == "Animation" ||
                    (found != schema.end() && found->second.Type == "string"))
                    return value;
            }
            if (!text.count(key))
            {
                auto parsed = J::parse(value, nullptr, false);
                if (parsed.is_number() || parsed.is_boolean())
                    return parsed;
            }
            return value;
        }

        void CheckStored(const J& input, const J& output, const std::string& path)
        {
            if (input.is_object())
                for (const auto& [key, child] : input.items())
                {
                    Check(output.contains(key),
                          "Unknown or unused field " + path + "." + key + AssetFields::Suggest(key, output));
                    CheckStored(child, output.at(key), path + "." + key);
                }
            else if (input.is_array())
            {
                Check(output.is_array() && input.size() == output.size(), "Check the list length at " + path);
                for (size_t i = 0; i < input.size(); ++i)
                    CheckStored(input[i], output[i], path + "[" + std::to_string(i) + "]");
            }
            else if (input != output)
            {
                // YAML stores many source numbers as floats. Only allow their round-trip error.
                Check(input.is_number() && output.is_number() &&
                          (input.is_number_float() || output.is_number_float()) &&
                          input.get<float>() == output.get<float>(),
                      "Value is not valid for " + path + ". The source would store " + output.dump());
            }
        }

        void DescribeFields(J& fields, const J& value, const std::string& path)
        {
            fields[path] = value.type_name();
            if (value.is_object())
                for (const auto& [key, child] : value.items())
                    DescribeFields(fields, child, path.empty() ? key : path + "." + key);
            if (value.is_array())
                for (const auto& child : value)
                    DescribeFields(fields, child, path + "[]");
        }

        bool EditBus(J& model, const AssetFields::Field& field, const std::string& op, const J& args)
        {
            auto& buses = model.at("Buses");
            for (size_t i = 0; i < buses.size(); ++i)
            {
                const bool rename = op == "write" && field.Parent == &buses[i] && field.Key == "Name";
                const bool remove = op == "remove" && field.Parent == &buses && field.Index == i;
                if (!rename && !remove)
                    continue;
                auto layout = Checked(ParseAudioBusLayout(model.dump()));
                auto error  = rename ? AudioMixerEditing::RenameBus(layout, i, args.at("value").get<std::string>()) :
                                       AudioMixerEditing::RemoveBus(layout, i);
                if (error)
                    throw std::invalid_argument(*error);
                model = Fields(YAML::Load(Checked(SerializeAudioBusLayout(layout))));
                return true;
            }
            return false;
        }

        AssetFields::Field Locate(J& model, const std::string& path, bool writing)
        {
            if (path.empty() || path == "source")
                return {&model};
            if (model.contains(path))
                return {&model.at(path), &model, path};
            if (path.front() == '/')
            {
                J::json_pointer pointer(path);
                auto&           parent = model.at(pointer.parent_pointer());
                if (writing && parent.is_object())
                    return {&parent[pointer.back()], &parent, pointer.back()};
                auto& value = model.at(pointer);
                return {&value,
                        &parent,
                        pointer.back(),
                        parent.is_array() ? size_t(std::stoull(pointer.back())) : SIZE_MAX};
            }
            return AssetFields::Find(model, path, writing, "source");
        }
    } // namespace

    J UIFields(const std::string& text) { return Fields(YAML::Load(text), {}, true); }

    const Codec& Get(Kind kind)
    {
        if (kind >= Kind::AudioEvent && kind <= Kind::MusicSet)
            return AudioSourceCodec(kind);
        if (kind >= Kind::PhysicsMaterial && kind <= Kind::Retarget)
            return CharacterCodec(kind);
        if (kind >= Kind::Volume && kind <= Kind::RenderTexture)
            return RenderCodec(kind);
        if (kind >= Kind::UI && kind <= Kind::Strings)
            return UICodec(kind);
        return Effect(kind);
    }

    J Describe(Kind kind)
    {
        J result = {{"extension", SourceExtensions[size_t(kind)]},
                    {"paths",
                     "Read source for all values. Use Field[index].Name, a unique name in brackets or a JSON pointer "
                     "for keys containing dots. Describe an asset for its stored fields."}};
        if (kind == Kind::Ragdoll || kind == Kind::Cloth)
        {
            result["source"] = kind == Kind::Ragdoll ? "Skeleton path or ID" :
                                                       "Mesh path or ID. Set value.Section to select a section";
            result["fields"] = kind == Kind::Ragdoll ? J {{"Skeleton", "asset:Skeleton"},
                                                          {"Bodies", "array"},
                                                          {"SkeletonSignature", "number"},
                                                          {"Constraints", "array"},
                                                          {"DefaultLayer", "number"},
                                                          {"DisabledCollisionPairs", "array"}} :
                                                       J {{"Mesh", "asset:StaticMesh"},
                                                          {"Section", "number"},
                                                          {"WeldEpsilon", "number"},
                                                          {"TopologyHash", "number"},
                                                          {"VertexCount", "number"},
                                                          {"RenderToSim", "array"},
                                                          {"Representatives", "array"},
                                                          {"Triangles", "array"},
                                                          {"RestPositions", "array"},
                                                          {"MaxDistance", "array"},
                                                          {"BackstopDistance", "array"},
                                                          {"BackstopRadius", "array"},
                                                          {"BendMultiplier", "array"},
                                                          {"StretchMultiplier", "array"}};
            return result;
        }
        if (kind >= Kind::UI && kind <= Kind::Strings)
        {
            DescribeUI(kind, result);
            if (kind == Kind::UI)
            {
                UIData   sample;
                UIWidget widget;
                widget.Name               = "Title";
                widget.ID                 = 1;
                widget.Type               = UIWidgetType::Text;
                widget.Properties["Text"] = "Start";
                sample.Widgets.push_back(widget);
                sample.Exposed.push_back({"Caption", 1, "Text"});
                sample.Animations.push_back({"Show", 1, 30, {{1, "Opacity", {}}}});
                sample.Animations.front().Tracks.front().Curve.Keys.emplace_back();
                sample.OnOpen = sample.OnClose = "Show";
                DescribeFields(result["fields"], UIFields(DumpUISource(sample)), "");
            }
        }
        AssetDocuments              tools;
        const std::filesystem::path file("New");
        Access                      access {file, tools, {}, {}, result};
        auto                        defaults = Fields(Get(kind).Create(access, J::object()));
        if (kind == Kind::Volume)
        {
            VolumeProfileData profile;
            for (const auto& parameter : VolumeParameters())
                profile.Overrides[profile.Overrides.size()] = parameter.Read({}, {});
            defaults = Fields(YAML::Load(SerializeVolumeProfile(profile)));
        }
        if (kind == Kind::VfxModule)
            defaults.erase("AssetID");
        if (kind == Kind::AudioEvent || kind == Kind::Action || kind == Kind::MusicSet)
        {
            // These formats require a clip even to serialize defaults. Describe the entry, then omit the example.
            const auto clip = AssetID(SourceAssetID::Generate(), 1).ToString();
            if (kind == Kind::AudioEvent)
            {
                defaults["Entries"].push_back({{"Clip", clip}});
                result["source"] = "Audio clip path or ID, or set value.Entries to a list of {Clip,Weight}";
            }
            else if (kind == Kind::Action)
            {
                defaults["Clip"] = clip;
                result["source"] = "Animation clip path or ID";
            }
            else
            {
                defaults["Segments"].push_back({{"Name", "A"}, {"Layers", J::array({{{"Clip", clip}}})}});
                defaults["States"].push_back({{"Name", "Start"}, {"Segment", "A"}});
                result["source"] = "Set value.Segments and value.States. Use clip names or paths in Layers";
            }
            defaults = Fields(YAML::Load(Get(kind).Snapshot(defaults.dump())));
            DescribeFields(result["fields"], defaults, "");
            if (kind == Kind::Action)
                defaults.erase("Clip");
            else if (kind == Kind::AudioEvent)
                defaults["Entries"].clear();
            else
            {
                defaults["Segments"].clear();
                defaults["States"].clear();
            }
        }
        if (kind == Kind::VfxSystem)
            result["source"] =
                "Emitter template name, emitter path or system path. Use explain with duration or capture with times";
        DescribeFields(result["fields"], defaults, "");
        result["defaults"] = std::move(defaults);
        return result;
    }

    std::optional<std::string>
    Apply(Kind kind, const Access& access, const std::string& op, const J& args, const std::string& current, J& result)
    {
        const auto& codec  = Get(kind);
        const bool  create = op == "create";
        const bool  ui     = kind >= Kind::UI && kind <= Kind::Strings;
        auto        source = create ? codec.Create(access, args) : YAML::Load(current);
        auto        model  = Fields(source, {}, ui);
        const auto  before = ui ? model : J();
        auto        locate = [&](const std::string& path, bool writing) {
            auto key = kind == Kind::UI ? WidgetPath(model, path) : path;
            if (writing && (kind == Kind::UI || kind == Kind::UIStyle) && !key.empty() && key.front() != '/')
            {
                const auto properties = key.find(".Properties.");
                if (properties != key.npos || kind == Kind::UIStyle)
                {
                    auto first = properties == key.npos ? 0 : properties + 12;
                    auto field = key.substr(first, key.find('.', first) - first);
                    if (field == "States" || field == "Overrides" || field == "Icons")
                    {
                        for (auto end = key.find('.', first); end != key.npos; end = key.find('.', end + 1))
                        {
                            auto* block = Locate(model, key.substr(0, end), true).Value;
                            if (block->is_null())
                                *block = J::object();
                            if (field != "States" || end > first + field.size())
                                break;
                        }
                    }
                }
            }
            return Locate(model, key, writing);
        };
        if (op == "describe")
        {
            result = {{"extension", SourceExtensions[size_t(kind)]}};
            if (ui)
                DescribeUI(kind, result);
            DescribeFields(result["fields"], model, "");
            return {};
        }
        if (op == "read")
        {
            if (args.contains("paths"))
                for (const auto& path : args.at("paths"))
                    result["values"][path.get<std::string>()] = *locate(path.get<std::string>(), false).Value;
            else
                result["value"] = *locate(args.value("path", ""), false).Value;
            return {};
        }
        if (op == "capture" || op == "simulate" || op == "explain")
        {
            Check(codec.Preview != nullptr, "This asset has no preview");
            codec.Preview(access, op, args, model, result);
            return {};
        }
        if (create && args.contains("value"))
        {
            Check(args.at("value").is_object(), "Use an object for the initial fields");
            model.update(args.at("value"), true);
        }
        bool changedID = false;
        if (!create && op != "validate" && op != "save")
        {
            const auto path = args.at("path").get<std::string>();
            Check(!path.empty(), "Choose a field path or source");
            if (kind == Kind::Volume && path != "source" && path.front() != '/')
            {
                const auto& parameters = VolumeParameters();
                Check(model.contains(path) || std::any_of(parameters.begin(),
                                                          parameters.end(),
                                                          [&](const auto& parameter) { return parameter.ID == path; }),
                      "Unknown volume parameter " + path);
                if (op == "write")
                    model.emplace(path, nullptr);
            }
            if (kind == Kind::UI && op == "add" && (path == "Exposed" || path == "Animations"))
                model.emplace(path, J::array());
            auto field = locate(path, op == "write");
            if (kind == Kind::UI && op == "write" && field.Key == "ID" && field.Parent &&
                field.Parent->contains("Rect"))
            {
                changedID     = true;
                auto retarget = [&](J& items) {
                    for (auto& row : items)
                        if (row.at("WidgetID") == *field.Value)
                            row["WidgetID"] = args.at("value");
                };
                if (model.contains("Exposed"))
                    retarget(model.at("Exposed"));
                if (model.contains("Animations"))
                    for (auto& clip : model.at("Animations"))
                        retarget(clip.at("Tracks"));
            }
            if (kind == Kind::UI && model.contains("Animations") && (op == "write" || op == "remove"))
                for (auto& clip : model.at("Animations"))
                {
                    bool rename = field.Parent == &clip && field.Key == "Name" && op == "write";
                    bool remove = field.Value == &clip && op == "remove";
                    if (rename || remove)
                        UpdateTriggers(model,
                                       clip.at("Name").get<std::string>(),
                                       rename ? args.at("value").get<std::string>() : "");
                }
            if (!(kind == Kind::AudioBus && EditBus(model, field, op, args)) &&
                !(kind == Kind::UI && op == "add" && TransferWidget(model, path, args.at("value"))))
            {
                if (op == "write")
                    *field.Value = args.at("value");
                else if (op == "add")
                {
                    Check(field.Value->is_array(), "Choose a list");
                    field.Value->push_back(args.at("value"));
                }
                else if (op == "remove")
                {
                    Check(field.Parent != nullptr, "Choose an item or optional field");
                    if (field.Index != SIZE_MAX)
                        field.Parent->erase(field.Index);
                    else
                        field.Parent->erase(field.Key);
                }
                else if (op == "reorder")
                    AssetFields::MoveItem(*field.Value, args);
                else
                    throw std::invalid_argument("Unsupported asset operation " + op);
            }
        }
        if (kind == Kind::UI && !changedID && !create && op != "save" && op != "validate" &&
            args.value("path", "") != "source")
            UpdateWidgetReferences(before, model);
        if (kind == Kind::UI && (args.value("path", "") == "Version" || args.value("path", "") == "/Version") &&
            model.at("Version") != before.at("Version"))
            throw std::invalid_argument("The UI version follows the animation list");
        codec.Validate(access, model);
        auto snapshot = codec.Snapshot(ui ? EncodeUIFields(source, before, model) : model.dump());
        CheckStored(model, Fields(YAML::Load(snapshot), {}, ui), "source");
        if (ui)
        {
            auto checks = CheckUIFile(access, kind, current, snapshot, args, op == "validate");
            if (op == "validate")
                result = std::move(checks);
        }
        if (op == "validate" || op == "save")
        {
            if (!result.contains("valid"))
                result["valid"] = true;
            return {};
        }
        return snapshot;
    }
} // namespace Kans::SourceEditing
