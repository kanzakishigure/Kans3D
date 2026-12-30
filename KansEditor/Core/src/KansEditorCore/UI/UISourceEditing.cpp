#include <set>
#include "Kans3D/UI/StringTable.h"
#include "Kans3D/UI/UIAsset.h"
#include "Kans3D/UI/UIPropertySchema.h"
#include "KansEditorCore/Assets/AssetFields.h"
#include "KansEditorCore/Assets/SourceEditing.h"

namespace Kans::SourceEditing
{
    using AssetFields::Check;
    namespace
    {
        UIData Screen(const std::string& text)
        {
            return Checked(ParseUISource(reinterpret_cast<const std::byte*>(text.data()), text.size()));
        }

        template<class Nodes, class F>
        void Walk(Nodes& nodes, const std::string& prefix, const F& visit)
        {
            Check(nodes.is_array(), "Widgets and Children must be lists");
            for (auto& node : nodes)
            {
                const auto path = prefix + node.at("Name").template get<std::string>();
                visit(node, path);
                if (node.contains("Children"))
                    Walk(node.at("Children"), path + "/", visit);
            }
        }

        void ResolveProperty(const Access& access, const std::string& name, J& value)
        {
            auto resolve = [&](J& key, AssetType type) {
                auto text = key.get<std::string>();
                if (!text.empty() && text != AssetID().ToString() && !AssetID::FromString(text).IsValid())
                    key = access.Resolve(text, AssetTypeName(type)).ToString();
            };
            const auto& assets = UIAssetProperties();
            if (auto it = assets.find(name); it != assets.end())
                resolve(value, it->second);
            else if (name == "Icons")
                for (auto& icon : value)
                    resolve(icon, AssetType::Texture);
            else if (name == "States")
                for (auto& state : value)
                    for (auto& [field, item] : state.items())
                        ResolveProperty(access, field, item);
        }

        // Reuse unchanged YAML nodes, including the ordering and style of property bags.
        YAML::Node Merge(const YAML::Node& source, const J& before, const J& value)
        {
            if (source.IsDefined() && before == value)
                return source;
            if (!value.is_structured())
                return YAML::Load(value.dump());
            YAML::Node result(value.is_array() ? YAML::NodeType::Sequence : YAML::NodeType::Map);
            if (source.IsDefined())
                result.SetStyle(source.Style());
            if (value.is_array())
            {
                for (size_t i = 0; i < value.size(); ++i)
                    result.push_back(before.is_array() && i < before.size() ? Merge(source[i], before[i], value[i]) :
                                                                              Merge({}, {}, value[i]));
                return result;
            }
            if (before.is_object())
                for (const auto& item : source)
                {
                    auto key = item.first.Scalar();
                    if (value.contains(key))
                        result[key] = Merge(item.second, before.at(key), value.at(key));
                }
            for (const auto& [key, child] : value.items())
                if (!before.contains(key))
                    result[key] = Merge({}, {}, child);
            return result;
        }

        using Paths = std::map<std::string, uint64_t>;
        void Rewrite(J& node, const std::string& root, const Paths& old, const std::map<uint64_t, std::string>& paths)
        {
            if (!node.contains("Properties"))
                return;
            auto& props = node.at("Properties");
            for (const std::string key : {"NavUp",
                                          "NavDown",
                                          "NavLeft",
                                          "NavRight",
                                          "Fill",
                                          "Check",
                                          "Handle",
                                          "Viewport",
                                          "Content",
                                          "Placeholder"})
            {
                auto link = props.value(key, key == "Content" && node.at("Type") == "ScrollView" ? "Content" : "");
                if (link.empty())
                    continue;
                const bool relative = key.compare(0, 3, "Nav") && old.count(root + "/" + link);
                auto       full     = relative ? root + "/" + link : link;
                auto       part     = full;
                while (!old.count(part) && part.find('/') != part.npos)
                    part.resize(part.rfind('/'));
                if (!old.count(part))
                    continue;
                auto target = paths.find(old.at(part));
                if (target == paths.end())
                    props[key] = "";
                else if (target->second != part)
                {
                    auto next = target->second + full.substr(part.size());
                    if (relative)
                    {
                        auto prefix = paths.at(node.at("ID").get<uint64_t>()) + "/";
                        if (next.rfind(prefix, 0) == 0)
                            next.erase(0, prefix.size());
                    }
                    if (link != next)
                        props[key] = next;
                }
            }
        }

        void Prepare(const Access& access, J& model)
        {
            std::set<uint64_t> used;
            auto&              nodes = model.at("Widgets");
            Walk(nodes, "", [&](J& node, const std::string&) {
                if (node.contains("ID"))
                    used.insert(node.at("ID").get<uint64_t>());
            });
            uint64_t next = 1;
            Paths    paths;
            Walk(nodes, "", [&](J& node, const std::string& path) {
                if (!node.contains("ID"))
                {
                    while (used.count(next))
                        ++next;
                    node["ID"] = next++;
                }
                paths[path] = node.at("ID").get<uint64_t>();
                if (!node.contains("Properties"))
                    return;
                auto& props = node.at("Properties");
                for (auto& [key, value] : props.items())
                    ResolveProperty(access, key, value);
                if (node.at("Type") == "UIInstance" && props.contains("Overrides"))
                {
                    auto id    = AssetID::FromString(props.at("UI").get<std::string>());
                    auto child = Screen(access.Source(id, "UI"));
                    for (const auto& item : child.Exposed)
                        if (props.at("Overrides").contains(item.Name))
                            ResolveProperty(access, item.Property, props.at("Overrides").at(item.Name));
                }
            });
            auto target = [&](J& row) {
                auto& id = row.at("WidgetID");
                if (id.is_string())
                {
                    auto path = id.get<std::string>();
                    Check(paths.count(path), "No widget at " + path);
                    id = paths.at(path);
                }
            };
            if (model.contains("Exposed"))
            {
                for (auto& item : model.at("Exposed"))
                    target(item);
                if (model.at("Exposed") == J::array())
                    model.erase("Exposed");
            }
            if (model.contains("Animations"))
            {
                for (auto& clip : model.at("Animations"))
                {
                    if (!clip.contains("Tracks"))
                        continue;
                    for (auto& track : clip.at("Tracks"))
                    {
                        target(track);
                        if (!track.contains("Keys"))
                            continue;
                        for (auto& frame : track.at("Keys"))
                            for (auto field : {"Value", "InTangent", "OutTangent"})
                                if (frame.contains(field))
                                {
                                    auto& v = frame.at(field);
                                    if (v.is_number())
                                        v = J::array({v, 0, 0, 0});
                                    else if (v.is_array() && v.size() == 2 &&
                                             track.at("Property").get<std::string>().rfind("Rect.", 0) == 0 &&
                                             track.at("Property") != "Rect.Rotation")
                                        v.push_back(0), v.push_back(0);
                                }
                    }
                }
                if (model.at("Animations") == J::array())
                    model.erase("Animations");
            }
            for (auto field : {"OnOpen", "OnClose"})
                if (model.contains(field) && model.at(field) == "")
                    model.erase(field);
            model["Version"] = model.contains("Animations") ? 2 : 1;
        }
    } // namespace

    std::string EncodeUIFields(const YAML::Node& source, const J& before, const J& value)
    {
        return YAML::Dump(Merge(source, before, value));
    }

    std::string WidgetPath(const J& model, const std::string& path)
    {
        if (path.rfind("Widgets[", 0) != 0)
            return path;
        const auto end = path.find(']');
        Check(end != path.npos, "Close the widget path with ]");
        auto name = path.substr(8, end - 8);
        if (!name.empty() && name.front() == '/')
            name.erase(0, 1);
        else if (name.find_first_not_of("0123456789") == name.npos)
            return path;
        std::string result = "Widgets";
        const J*    nodes  = &model.at("Widgets");
        for (size_t start = 0;;)
        {
            auto   slash = name.find('/', start);
            auto   part  = name.substr(start, slash - start);
            size_t index = 0;
            while (index < nodes->size() && nodes->at(index).at("Name") != part)
                ++index;
            Check(index < nodes->size(), "No widget at " + name);
            result += "[" + std::to_string(index) + "]";
            if (slash == name.npos)
                return result + path.substr(end + 1);
            nodes = &nodes->at(index).at("Children");
            result += ".Children";
            start = slash + 1;
        }
    }

    void UpdateTriggers(J& model, const std::string& from, const std::string& to)
    {
        for (auto field : {"OnOpen", "OnClose"})
            if (model.value(field, "") == from)
                model[field] = to;
        Walk(model.at("Widgets"), "", [&](J& node, const std::string&) {
            auto& props = node.at("Properties");
            if (props.contains("States"))
                for (auto& state : props.at("States"))
                    if (state.value("Animation", "") == from)
                    {
                        if (to.empty())
                            state.erase("Animation");
                        else
                            state["Animation"] = to;
                    }
        });
    }

    void UpdateWidgetReferences(const J& before, J& model)
    {
        Paths                           old;
        std::map<uint64_t, std::string> paths;
        Walk(before.at("Widgets"), "", [&](const J& node, const std::string& path) {
            old.emplace(path, node.at("ID").get<uint64_t>());
        });
        Walk(model.at("Widgets"), "", [&](J& node, const std::string& path) {
            if (node.contains("ID"))
                paths.emplace(node.at("ID").get<uint64_t>(), path);
        });
        if (std::all_of(old.begin(), old.end(), [&](const auto& entry) {
                return paths.count(entry.second) && paths.at(entry.second) == entry.first;
            }))
            return;
        std::map<uint64_t, std::string> originals;
        for (const auto& [path, id] : old)
            originals.emplace(id, path);
        Walk(model.at("Widgets"), "", [&](J& node, const std::string&) {
            auto id = node.value("ID", uint64_t(0));
            if (originals.count(id))
                Rewrite(node, originals.at(id), old, paths);
        });
        auto prune = [&](J& items) {
            if (!items.is_array())
                return;
            items.erase(std::remove_if(items.begin(),
                                       items.end(),
                                       [&](const J& item) {
                                           const auto& id = item.at("WidgetID");
                                           return id.is_number_unsigned() && originals.count(id.get<uint64_t>()) &&
                                                  !paths.count(id.get<uint64_t>());
                                       }),
                        items.end());
        };
        if (model.contains("Exposed"))
            prune(model.at("Exposed"));
        if (model.contains("Animations"))
            for (auto& clip : model.at("Animations"))
                prune(clip.at("Tracks"));
    }

    bool TransferWidget(J& model, const std::string& path, const J& value)
    {
        const bool copy = value.contains("copy");
        if (!copy && !value.contains("move"))
            return false;
        Check(!copy || !value.contains("move"), "Choose either copy or move");
        const auto name   = value.at(copy ? "copy" : "move").get<std::string>();
        const auto from   = WidgetPath(model, "Widgets[/" + name + "]");
        auto       source = AssetFields::Find(model, from, false, "source");
        J          node   = *source.Value;
        if (value.contains("Name"))
            node["Name"] = value.at("Name");
        auto target = AssetFields::Find(model, WidgetPath(model, path), false, "source");
        Check(target.Key == "Children" || path == "Widgets", "Choose Widgets or a widget's Children");
        uint64_t parent = path == "Widgets" ? 0 : target.Parent->at("ID").get<uint64_t>();
        if (copy)
        {
            std::set<uint64_t> used;
            std::string        prefix;
            Walk(model.at("Widgets"), "", [&](J& item, const std::string& full) {
                auto id = item.at("ID").get<uint64_t>();
                used.insert(id);
                if (id == parent)
                    prefix = full + "/";
            });
            Paths                           old;
            std::map<uint64_t, std::string> paths;
            std::map<uint64_t, uint64_t>    ids;
            J                               forest = J::array({node});
            uint64_t                        next   = 1;
            auto                            root   = node.at("Name").get<std::string>();
            Walk(forest, "", [&](J& item, const std::string& full) {
                auto id                              = item.at("ID").get<uint64_t>();
                old[name + full.substr(root.size())] = id;
                paths[id]                            = prefix + full;
                while (used.count(next))
                    ++next;
                ids[id] = next++;
            });
            Walk(forest, "", [&](J& item, const std::string& full) {
                Rewrite(item, name + full.substr(root.size()), old, paths);
                item["ID"] = ids.at(item.at("ID").get<uint64_t>());
            });
            node = std::move(forest.front());
            if (model.contains("Animations"))
                for (auto& clip : model.at("Animations"))
                {
                    auto& tracks = clip.at("Tracks");
                    for (auto track : J(tracks))
                    {
                        auto id = track.at("WidgetID").get<uint64_t>();
                        if (ids.count(id))
                        {
                            track["WidgetID"] = ids.at(id);
                            tracks.push_back(std::move(track));
                        }
                    }
                }
        }
        else
            source.Parent->erase(source.Index);
        J* destination = parent ? nullptr : &model.at("Widgets");
        if (parent)
            Walk(model.at("Widgets"), "", [&](J& item, const std::string&) {
                if (item.at("ID") == parent)
                    destination = &item.at("Children");
            });
        Check(destination, "Cannot move a widget inside itself");
        destination->push_back(std::move(node));
        return true;
    }

    void DescribeUI(Kind kind, J& result)
    {
        if (kind == Kind::UI)
        {
            result["targets"] = "WidgetID accepts a widget path or numeric ID for Exposed and Animations[].Tracks.";
            result["stateFields"]["Animation"] = "string";
            result["capture"] = "Set size (1920x1080), locale, out and optionally widget, state, animation, seconds.";
            result["widgets"] = "Widgets[Menu/Play].Rect.Size. Add to Widgets or Widgets[Menu].Children with "
                                "{Name, Type, Rect?, Properties?, Children?}, {move: path} or {copy: path, Name}.";
            for (const auto& [name, info] : UIPropertySchema())
            {
                result["properties"][name] = info.Type;
                if (!info.Choices.empty())
                    result["choices"][name] = info.Choices;
            }
        }
        if (kind != Kind::Strings)
        {
            for (const auto& key : UIStyleKeys())
                result["stateFields"][key] = UIPropertySchema().at(key).Type;
            for (const auto& [name, type] : UIAssetProperties())
                if (kind == Kind::UI || result["stateFields"].contains(name))
                    result["assets"][name] = AssetTypeName(type);
        }
    }

    const Codec& UICodec(Kind kind)
    {
        static const Codec screen {[](const std::string& text) { return Checked(SerializeUISource(Screen(text))); },
                                   [](const Access&, const J&) {
                                       UIData data;
                                       data.ScaleMode = UIScaleMode::ScaleWithScreenSize;
                                       return YAML::Load(DumpUISource(data));
                                   },
                                   Prepare,
                                   PreviewUI};
        static const Codec style {
            [](const std::string& text) {
                return Checked(SerializeUIStyle(
                    Checked(ParseUIStyle(reinterpret_cast<const std::byte*>(text.data()), text.size()))));
            },
            [](const Access&, const J&) { return YAML::Load("WidgetTypes: [Button]\nStates: {Normal: {}}"); },
            [](const Access& access, J& model) { ResolveProperty(access, "States", model.at("States")); },
            PreviewUI};
        static const Codec strings {[](const std::string& text) {
                                        return Checked(SerializeStringTable(Checked(ParseStringTable(
                                            reinterpret_cast<const std::byte*>(text.data()), text.size()))));
                                    },
                                    [](const Access&, const J&) {
                                        return YAML::Load("Version: 1\nDefaultLocale: en\nLocales: [en]\nEntries: {}");
                                    },
                                    [](const Access&, J&) {}};
        return kind == Kind::UI ? screen : kind == Kind::UIStyle ? style : strings;
    }
} // namespace Kans::SourceEditing
