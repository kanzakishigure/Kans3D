#include <yaml-cpp/yaml.h>

namespace Kans
{
    namespace
    {
        using PrefabArgs = nlohmann::json;

        std::string PrefabName(Entity root)
        {
            const auto& link = root.GetComponent<PrefabInstanceComponent>();
            return link.Definition ? link.Definition->GetData().Name : root.GetComponent<TagComponent>().Tag;
        }

        std::string ObjectNumber(Entity item) { return std::to_string(uint64_t(item.GetUUID())); }

        struct ChangeLine
        {
            Entity             Owner, Part;
            std::string        Key, Path, Value;
            bool               Lost  = false;
            const PrefabField* Field = nullptr;
            std::string        Base;
        };

        std::string ChangeLabel(const std::string& path)
        {
            auto name = path.substr(path.find_last_of('.') + 1);
            if (path.find(".Materials.") != std::string::npos)
                return "Material " + name;
            if (name.size() > 9 && name.compare(name.size() - 9, 9, "Component") == 0)
                name.resize(name.size() - 9);
            return name;
        }

        bool ChangeColor(const std::string& value, ImVec4& color)
        {
            if (value.empty())
                return false;
            const YAML::Node data = YAML::Load(value);
            if (!data.IsSequence() || (data.size() != 3 && data.size() != 4))
                return false;
            color = {data[0].as<float>(0),
                     data[1].as<float>(0),
                     data[2].as<float>(0),
                     data.size() == 4 ? data[3].as<float>(1) : 1};
            return true;
        }

        std::vector<float> ChangeCurve(const std::string& value)
        {
            std::vector<float> samples;
            if (value.empty())
                return samples;
            const YAML::Node keys = YAML::Load(value);
            if (!keys.IsSequence())
                return samples;
            for (const YAML::Node key : keys)
            {
                const YAML::Node sample = key.IsMap() ? key["Value"] : key;
                if (!sample || (!sample.IsScalar() && (!sample.IsSequence() || !sample.size())))
                    return {};
                samples.push_back(sample.IsScalar() ? sample.as<float>(0) : sample[0].as<float>(0));
            }
            return samples;
        }

        bool DrawCurveChange(const ChangeLine& row)
        {
            if (!row.Field || row.Path.find("Curve") == std::string::npos)
                return false;
            auto before = ChangeCurve(row.Base);
            auto after  = ChangeCurve(row.Field->Value);
            if (before.empty() || after.empty())
                return false;
            float bottom = 0, top = 1;
            for (const auto* values : {&before, &after})
                for (float value : *values)
                {
                    bottom = std::min(bottom, value);
                    top    = std::max(top, value);
                }
            const ImVec2 size {EditorTheme::Px(64), ImGui::GetFrameHeight()};
            ImGui::BeginGroup();
            ImGui::TextUnformatted(ChangeLabel(row.Path.substr(0, row.Path.find(".Keys"))).c_str());
            ImGui::SameLine();
            ImGui::PlotLines("##Before", before.data(), int(before.size()), 0, nullptr, bottom, top, size);
            ImGui::SameLine();
            ImGui::TextUnformatted(ICON_FA_ARROW_RIGHT);
            ImGui::SameLine();
            ImGui::PlotLines("##After", after.data(), int(after.size()), 0, nullptr, bottom, top, size);
            ImGui::EndGroup();
            return true;
        }

        struct ChangeSwatches
        {
            ImVec4 Before, After;
        };

        std::string FieldPath(const PrefabField& field)
        {
            std::string path;
            for (const auto& name : field.Path)
                path += (path.empty() ? "" : ".") + name;
            return path;
        }

        std::string ApplyReason(Scene& scene, Entity root, const PrefabField& field)
        {
            if (field.Value.empty())
                return {};
            const auto path  = FieldPath(field);
            auto       check = [&](auto&& self, const YAML::Node& value, const std::string& key) -> std::string {
                if (value.IsMap())
                {
                    for (const auto& pair : value)
                        if (auto reason = self(self, pair.second, key + "." + pair.first.Scalar()); !reason.empty())
                            return reason;
                }
                else if (value.IsSequence())
                {
                    for (size_t i = 0; i < value.size(); ++i)
                        if (auto reason = self(self, value[i], key + "." + std::to_string(i)); !reason.empty())
                            return reason;
                }
                else if (value.IsScalar() && key.rfind("ScriptComponent.", 0) == 0 &&
                         key.find(".Fields.") != std::string::npos && key.find(".$entity") == std::string::npos &&
                         value.Scalar().find("\"$entity\"") != std::string::npos)
                {
                    const auto data = PrefabArgs::parse(value.Scalar(), nullptr, false);
                    if (data.is_object() || data.is_array())
                        return self(self, YAML::Load(data.dump()), key);
                }
                else if (value.IsScalar() &&
                         (SceneOperations::EntityReference(key) || key.find(".$entity") != std::string::npos))
                {
                    const auto id     = value.as<uint64_t>(0);
                    auto       object = scene.GetEntityByUUID(id);
                    if (id && object != root && (!object || !scene.IsDescendantOf(object, root)))
                        return key + " refers to " + (object ? EntityLabel(object) : std::to_string(id)) +
                               " outside this prefab.";
                }
                return {};
            };
            return check(check, YAML::Load(field.Value), path);
        }

        const PrefabNodeOverride* ChangesOn(Scene& scene, Entity item)
        {
            auto        root = item;
            std::string key  = "@";
            if (item.HasComponent<PrefabOwnedComponent>() && !item.HasComponent<PrefabInstanceComponent>())
            {
                const auto& owned = item.GetComponent<PrefabOwnedComponent>();
                root              = scene.GetEntityByUUID(owned.Instance);
                key               = owned.NodeKey;
            }
            if (!root || !root.HasComponent<PrefabInstanceComponent>())
                return nullptr;
            const auto& changes = root.GetComponent<PrefabInstanceComponent>().Overrides;
            const auto  found   = changes.find(key);
            return found == changes.end() ? nullptr : &found->second;
        }

        std::vector<Entity> PrefabLevels(Scene& scene, Entity item)
        {
            std::vector<Entity> levels;
            for (auto owner = item; owner;)
            {
                if (owner.HasComponent<PrefabInstanceComponent>())
                    levels.push_back(owner);
                if (!owner.HasComponent<PrefabOwnedComponent>())
                    break;
                owner = scene.GetEntityByUUID(owner.GetComponent<PrefabOwnedComponent>().Instance);
            }
            return levels;
        }

        PrefabArgs ChangeStep(Scene& scene, Entity owner, std::string key, const std::string& path, Entity target)
        {
            const auto& link = owner.GetComponent<PrefabInstanceComponent>();
            if (!link.Authored)
                return {{"op", "revert_override"}, {"entity", ObjectNumber(owner)}, {"key", key}, {"field", path}};
            while (owner.HasComponent<PrefabOwnedComponent>())
            {
                const auto& part = owner.GetComponent<PrefabOwnedComponent>();
                key              = part.NodeKey + (key.empty() ? "" : "/" + key);
                owner            = scene.GetEntityByUUID(part.Instance);
            }
            PrefabArgs step = {{"entity", ObjectNumber(owner)}, {"op", target ? "prefab_apply" : "prefab_revert"}};
            if (!key.empty())
            {
                step["key"]   = key;
                step["scope"] = path.empty() ? "object" : "field";
            }
            if (!path.empty())
                step["field"] = path;
            if (target)
                step["target"] = ObjectNumber(target);
            return step;
        }

        std::string LabelKey(std::string label)
        {
            const auto suffix = label.find_first_of("(#");
            if (suffix != std::string::npos)
                label.resize(suffix);
            std::string result;
            for (unsigned char ch : label)
                if (std::isalnum(ch))
                    result += char(std::tolower(ch));
            if (result == "colour")
                return "color";
            if (result == "intensityunit")
                return "unit";
            if (result == "verticalfov")
                return "perspectivefov";
            return result;
        }

        size_t ChangeCount(const PrefabNodeOverride& edit)
        {
            size_t count = edit.Fields.size() + edit.Materials.size() + edit.LocalTransform.has_value() + edit.Removed;
            for (const auto& [key, nested] : edit.Nested)
                count += ChangeCount(nested);
            return count || edit.Empty() ? count : 1;
        }
    } // namespace
} // namespace Kans
