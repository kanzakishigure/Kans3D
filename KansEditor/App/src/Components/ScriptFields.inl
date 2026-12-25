namespace
{
    using FieldJson = nlohmann::json;

    AssetType ScriptAssetType(const std::string& type)
    {
        if (type == "Kans.SceneAsset")
            return AssetType::Scene;
        if (type == "Kans.TextureAsset")
            return AssetType::Texture;
        if (type == "Kans.MaterialAsset")
            return AssetType::Material;
        if (type == "Kans.StaticMeshAsset")
            return AssetType::StaticMesh;
        if (type == "Kans.MeshAsset")
            return AssetType::Mesh;
        if (type == "Kans.MeshSourceAsset")
            return AssetType::MeshSource;
        if (type == "Kans.EnvMapAsset")
            return AssetType::EnvMap;
        if (type == "Kans.ModelAsset")
            return AssetType::Model;
        if (type == "Kans.ShaderAsset")
            return AssetType::Shader;
        if (type == "Kans.SkeletonAsset")
            return AssetType::Skeleton;
        if (type == "Kans.AnimationClipAsset")
            return AssetType::AnimationClip;
        if (type == "Kans.AnimationControllerAsset")
            return AssetType::AnimationController;
        if (type == "Kans.AudioClipAsset")
            return AssetType::AudioClip;
        if (type == "Kans.FontAsset")
            return AssetType::Font;
        if (type == "Kans.UIAsset")
            return AssetType::UI;
        if (type == "Kans.ExpressionAsset")
            return AssetType::Expression;
        if (type == "Kans.ActionAsset")
            return AssetType::Action;
        if (type == "Kans.TimelineAsset")
            return AssetType::Timeline;
        if (type == "Kans.PhysicsMaterialAsset")
            return AssetType::PhysicsMaterial;
        if (type == "Kans.ClothAsset")
            return AssetType::Cloth;
        if (type == "Kans.RagdollAsset")
            return AssetType::Ragdoll;
        if (type == "Kans.VfxSystemAsset")
            return AssetType::VfxSystem;
        if (type == "Kans.VfxEmitterAsset")
            return AssetType::VfxEmitter;
        if (type == "Kans.VfxModuleAsset")
            return AssetType::VfxModule;
        if (type == "Kans.VectorFieldAsset")
            return AssetType::VectorField;
        if (type == "Kans.MaterialParameterCollectionAsset")
            return AssetType::MaterialParameterCollection;
        if (type == "Kans.AudioBusLayoutAsset")
            return AssetType::AudioBusLayout;
        if (type == "Kans.VideoClipAsset")
            return AssetType::VideoClip;
        if (type == "Kans.AudioEventAsset")
            return AssetType::AudioEvent;
        if (type == "Kans.AudioAttenuationAsset")
            return AssetType::AudioAttenuation;
        if (type == "Kans.AudioHRTFAsset")
            return AssetType::AudioHRTF;
        if (type == "Kans.MusicSetAsset")
            return AssetType::MusicSet;
        if (type == "Kans.VolumeProfileAsset")
            return AssetType::VolumeProfile;
        if (type == "Kans.RetargetProfileAsset")
            return AssetType::RetargetProfile;
        if (type == "Kans.GeometryCacheAsset")
            return AssetType::GeometryCache;
        return AssetType::None;
    }

    template<class T>
    bool ScriptNumber(FieldJson& value, const FieldJson& info, ImGuiDataType kind)
    {
        T    v = value.get<T>();
        bool changed;
        if (info.contains("from") && !info.at("from").is_null())
        {
            T lower = info.at("from").get<T>(), upper = info.at("to").get<T>();
            changed = ImGui::SliderScalar("##value", kind, &v, &lower, &upper);
        }
        else
            changed = ImGui::DragScalar("##value", kind, &v, std::is_integral_v<T> ? 1.f : 0.05f);
        if (changed)
            value = v;
        return changed;
    }

    bool ScriptLeaf(ComponentUI& ui, FieldJson& info, FieldJson& value, std::string label, bool modified)
    {
        const auto type = info.at("type").get<std::string>();
        auto&      meta = info["meta"];
        if (type.rfind("ref:", 0) == 0)
        {
            uint64_t id    = value.is_null() ? 0 : value.at("$entity").get<uint64_t>();
            auto*    scene = ui.GetScene();
            if (id && scene && !scene->GetEntityByUUID(UUID(id)))
                id = 0;
            const auto wanted  = type.substr(4);
            const auto classes = meta.is_object() ? meta.value("classes", ScriptTools::Names {}) : ScriptTools::Names {};
            if (!EntityField(label.c_str(), id, scene,
                             [&](Entity entity) { return ScriptTools::CanReference(entity, wanted, classes); }, "(none)"))
                return false;
            value = id ? FieldJson {{"$entity", id}, {"slot", 0}} : FieldJson(nullptr);
            return true;
        }
        if (value.is_object() && value.contains("$asset"))
        {
            auto id = AssetID::FromString(value.at("$asset").get<std::string>());
            if (!ui.AssetPicker(label.c_str(), ScriptAssetType(type), id))
                return false;
            value["$asset"] = id.ToString();
            return true;
        }
        if (!PropertyGrid::Row(label.c_str(),
                               info.contains("tooltip") ? info["tooltip"].get_ref<const std::string&>().c_str() :
                                                          nullptr,
                               modified))
            return false;
        if (type == "bool")
            return ImGui::Checkbox("##value", &value.get_ref<bool&>());
        if (type == "int")
            return ScriptNumber<int>(value, info, ImGuiDataType_S32);
        if (type == "long")
            return ScriptNumber<int64_t>(value, info, ImGuiDataType_S64);
        if (type == "uint")
            return ScriptNumber<uint32_t>(value, info, ImGuiDataType_U32);
        if (type == "ulong")
            return ScriptNumber<uint64_t>(value, info, ImGuiDataType_U64);
        if (type == "float")
            return ScriptNumber<float>(value, info, ImGuiDataType_Float);
        if (type == "double")
            return ScriptNumber<double>(value, info, ImGuiDataType_Double);
        if (type == "string")
        {
            std::string text = value.is_null() ? "" : value.get<std::string>();
            if (!ImGui::InputText("##value", &text))
                return false;
            value = text;
            return true;
        }
        if (type.rfind("enum:", 0) == 0)
        {
            auto current = value.get<std::string>();
            bool changed = false;
            if (ImGui::BeginCombo("##value", current.c_str()))
            {
                const bool  flags = meta.at("flags").get<bool>();
                std::string zero  = "0";
                for (size_t j = 0; j < meta.at("bits").size(); ++j)
                    if (meta.at("bits").at(j) == 0)
                        zero = meta.at("names").at(j).get<std::string>();
                for (const auto& item : meta.at("names"))
                {
                    auto name     = item.get<std::string>();
                    auto padded   = ", " + current + ", ";
                    auto pos      = padded.find(", " + name + ", ");
                    bool selected = pos != std::string::npos;
                    if (ImGui::Selectable(name.c_str(), selected))
                    {
                        if (!flags || name == zero || current == zero || current == "0")
                            value = name;
                        else if (!selected)
                            value = current + ", " + name;
                        else
                        {
                            padded.erase(pos, name.size() + 2);
                            value = padded.size() <= 4 ? zero : padded.substr(2, padded.size() - 4);
                        }
                        changed = true;
                    }
                }
                ImGui::EndCombo();
            }
            return changed;
        }
        if (!value.is_array() || value.size() > 4)
            return false;
        float v[4] {};
        for (size_t j = 0; j < value.size(); ++j)
            v[j] = value.at(j).get<float>();
        if (type == "Kans.Quaternion")
        {
            auto*          storage = ImGui::GetStateStorage();
            ScriptRotation rotation;
            const auto     key = ImGui::GetID("##angles");
            rotation.HasEdit   = storage->GetBool(key);
            if (rotation.HasEdit)
            {
                for (int j = 0; j < 3; ++j)
                    rotation.Degrees[j] = storage->GetFloat(key + 1 + j);
                for (int j = 0; j < 4; ++j)
                    rotation.Last[j] = storage->GetFloat(key + 4 + j);
            }
            rotation.Read(glm::quat(v[3], v[0], v[1], v[2]));
            if (!ImGui::DragFloat3("##degrees", &rotation.Degrees.x, 0.5f))
                return false;
            glm::quat q = rotation.Write();
            storage->SetBool(key, true);
            for (int j = 0; j < 3; ++j)
                storage->SetFloat(key + 1 + j, rotation.Degrees[j]);
            for (int j = 0; j < 4; ++j)
                storage->SetFloat(key + 4 + j, q[j]);
            value = {q.x, q.y, q.z, q.w};
            return true;
        }
        if (!(type == "Kans.Color" ? ImGui::ColorEdit4("##value", v) :
                                     ImGui::DragScalarN("##value", ImGuiDataType_Float, v, int(value.size()), 0.05f)))
            return false;
        for (size_t j = 0; j < value.size(); ++j)
            value[j] = v[j];
        return true;
    }

    enum class ListEdit
    {
        None,
        Up,
        Down,
        Remove
    };

    bool ScriptIcon(float x, const char* icon, const char* hint, bool enabled = true)
    {
        ImGui::SameLine(x);
        ImGui::BeginDisabled(!enabled);
        const auto h       = ImGui::GetFrameHeight();
        const bool clicked = ImGui::Button(icon, {h, h});
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s", hint);
        return clicked;
    }

    bool ScriptValue(ComponentUI&       ui,
                     FieldJson&         info,
                     FieldJson&         value,
                     const std::string& label,
                     bool               modified,
                     bool&              reset,
                     ListEdit*          edit  = nullptr,
                     size_t             index = 0,
                     size_t             count = 0)
    {
        const auto  raw    = info.value("name", std::string {});
        auto&       meta   = info["meta"];
        const bool  record = meta.contains("fields"), list = meta.contains("type");
        const auto  type = info.at("type").get<std::string>();
        std::string tip  = raw.empty() ? type : raw + " (" + type + ")";
        if (auto hint = info.value("tooltip", std::string {}); !hint.empty())
            tip += "\n" + hint;
        const auto  id      = ImGui::GetID("##expanded");
        auto*       storage = ImGui::GetStateStorage();
        bool        open = storage->GetBool(id, true), visible = false;
        const float h = ImGui::GetFrameHeight(), pitch = h + ImGui::GetStyle().ItemSpacing.x;
        const float right     = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
        const bool  picker    = type.rfind("ref:", 0) == 0 || value.contains("$asset");
        const float trailer   = edit ? 3 * pitch : picker && modified ? pitch : 0.f;
        PropertyGrid::NextRow = {raw.c_str(), tip.c_str(), list || record ? &open : nullptr, trailer, &visible};
        bool changed          = false;
        if (record || list)
        {
            if (!PropertyGrid::Row(label.c_str(), nullptr, modified))
                return false;
            storage->SetBool(id, open);
            ImGui::AlignTextToFramePadding();
            if (list)
            {
                ImGui::TextDisabled("%zu %s", value.size(), value.size() == 1 ? "element" : "elements");
                if (ScriptIcon(right - h - (modified ? pitch : 0) - (edit ? 3 * pitch : 0),
                               ICON_FA_PLUS "##add",
                               "Add element"))
                {
                    value.push_back(meta.at("zero"));
                    storage->SetBool(id, open = true);
                    changed = true;
                }
            }
            else if (value.is_null())
            {
                if (ImGui::Button("Create"))
                {
                    value   = meta.at("initial");
                    changed = true;
                }
            }
            else
                ImGui::Dummy({1, h});
        }
        else
        {
            ImGui::PushItemFlag(ImGuiItemFlags_LiveEditOnInput, false);
            changed = ScriptLeaf(ui, info, value, label, modified);
            ImGui::PopItemFlag();
            PropertyGrid::NextRow = {};
            if (!visible)
                return changed;
        }
        if (edit)
        {
            if (ScriptIcon(right - h - 2 * pitch, ICON_FA_ARROW_UP "##up", "Move up", index > 0))
                *edit = ListEdit::Up;
            if (ScriptIcon(right - h - pitch, ICON_FA_ARROW_DOWN "##down", "Move down", index + 1 < count))
                *edit = ListEdit::Down;
            if (ScriptIcon(right - h, ICON_FA_TRASH "##remove", "Remove element"))
                *edit = ListEdit::Remove;
        }
        if (modified && PropertyGrid::RowReset(true))
            reset = true;
        if ((!list && !record) || value.is_null() || (!open && !PropertyGrid::IsFiltering()))
            return changed;
        ImGui::Indent(h * 0.65f);
        if (record)
        {
            for (auto& child : meta.at("fields"))
            {
                if (child.at("hidden").get<bool>())
                    continue;
                auto key = child.at("name").get<std::string>();
                ImGui::PushID(key.c_str());
                if (!value.contains(key))
                    value[key] = meta.at("initial").at(key);
                changed |= ScriptValue(ui, child, value.at(key).at("value"), ScriptLabel(key), false, reset);
                ImGui::PopID();
            }
        }
        else
        {
            for (size_t j = 0; j < value.size(); ++j)
            {
                ImGui::PushID(int(j));
                ListEdit action = ListEdit::None;
                changed |= ScriptValue(
                    ui, meta, value.at(j), "[" + std::to_string(j) + "]", false, reset, &action, j, value.size());
                ImGui::PopID();
                if (action == ListEdit::None)
                    continue;
                if (action == ListEdit::Remove)
                    value.erase(j);
                else
                    value[j].swap(value[action == ListEdit::Up ? j - 1 : j + 1]);
                changed = true;
                break;
            }
        }
        ImGui::Unindent(h * 0.65f);
        return changed;
    }

    void
    DrawFields(Entity owner, ScriptEntry& entry, ComponentUI& ui, size_t slot, const std::vector<Entity>& selection)
    {
        if (entry.ClassName.empty())
            return;
        if (!ScriptEngine::EntityClassExists(entry.ClassName))
        {
            PropertyGrid::Text("Missing class",
                               entry.ClassName + " (" + std::to_string(entry.Fields.size()) + " stored fields)");
            return;
        }
        // Match repeated scripts by their ordinal within a class, independently of other classes.
        const auto& ownerEntries = owner.GetComponent<ScriptComponent>().Entries;
        size_t      ordinal      = 0;
        for (size_t index = 0; index < slot; ++index)
            if (ownerEntries[index].ClassName == entry.ClassName)
                ++ordinal;
        const bool live = ScriptEngine::GetSceneContext() != nullptr;
        struct Peer
        {
            Entity    Owner;
            size_t    Slot;
            FieldJson Values;
        };
        std::vector<Peer> peers;
        for (auto other : selection)
        {
            if (other == owner)
                continue;
            if (!other.HasComponent<ScriptComponent>())
                return;
            auto&  entries = other.GetComponent<ScriptComponent>().Entries;
            size_t found = 0, index = 0;
            for (; index < entries.size(); ++index)
                if (entries[index].ClassName == entry.ClassName && found++ == ordinal)
                    break;
            if (index == entries.size())
                return;
            const auto& candidate = entries[index];
            FieldJson   values;
            if (live || !candidate.Fields.empty())
            {
                auto fields =
                    FieldJson::parse(ScriptEngine::Fields(live ? uint64_t(other.GetUUID()) : 0,
                                                          candidate.InstanceID,
                                                          candidate.ClassName,
                                                          live ? nullptr : FieldJson(candidate.Fields).dump().c_str()),
                                     nullptr,
                                     false);
                if (!fields.is_array())
                    return;
                for (const auto& field : fields)
                {
                    const auto key = live ? "live" : "authored";
                    if (field.contains(key))
                        values[field.at("name").get<std::string>()] = field.at(key);
                }
            }
            peers.push_back({other, index, std::move(values)});
        }
        const auto authored = live || entry.Fields.empty() ? std::string {} : FieldJson(entry.Fields).dump();
        auto       rows     = FieldJson::parse(ScriptEngine::Fields(live ? uint64_t(owner.GetUUID()) : 0,
                                                                    entry.InstanceID,
                                                                    entry.ClassName,
                                                                    authored.empty() ? nullptr : authored.c_str()),
                                               nullptr,
                                               false);
        if (!rows.is_array())
            return;
        const ScriptEntry* inherited = nullptr;
        if (owner.HasComponent<PrefabOwnedComponent>() && ui.GetScene())
        {
            const auto& owned = owner.GetComponent<PrefabOwnedComponent>();
            auto        root  = ui.GetScene()->GetEntityByUUID(owned.Instance);
            if (root && root.HasComponent<PrefabInstanceComponent>())
            {
                const auto& nodes = root.GetComponent<PrefabInstanceComponent>().Nodes;
                auto        it    = nodes.find(owned.NodeKey);
                if (it != nodes.end())
                    for (const auto& source : it->second.BaseScripts.Entries)
                        if (source.InstanceID == entry.InstanceID && source.ClassName == entry.ClassName)
                            inherited = &source;
            }
        }
        for (auto& row : rows)
        {
            if (row.at("hidden").get<bool>())
                continue;
            auto name   = row.at("name").get<std::string>();
            auto stored = [&](const ScriptEntry& item) {
                auto it = item.Fields.find(name);
                for (auto& alias : row.at("aliases"))
                    if (it == item.Fields.end())
                        it = item.Fields.find(alias.get<std::string>());
                if (it != item.Fields.end())
                {
                    auto data = FieldJson::parse(it->second, nullptr, false);
                    if (data.contains("value") && data["type"] == row.at("type"))
                        return data;
                }
                return row.at("default");
            };
            auto data  = row.contains("live")     ? row.at("live") :
                         row.contains("authored") ? row.at("authored") :
                                                    stored(entry);
            bool mixed = false;
            for (const auto& peer : peers)
                mixed |= data != (peer.Values.contains(name) ? peer.Values.at(name) : row.at("default"));
            const auto header = row.at("header").get<std::string>();
            if (!header.empty())
            {
                ImGui::Spacing();
                ImGui::SeparatorText(header.c_str());
            }
            ImGui::PushID(name.c_str());
            bool modified = mixed || data != row.at("default");
            ImGui::PushItemFlag(ImGuiItemFlags_MixedValue, mixed);
            const bool overridden = inherited && stored(*inherited) != data;
            const auto start      = ImGui::GetCursorScreenPos();
            bool       reset      = false;
            bool       changed =
                ScriptValue(ui, row, data.at("value"), ScriptLabel(name) + (mixed ? " (mixed)" : ""), modified, reset);
            if (overridden)
                ImGui::GetWindowDrawList()->AddLine(start,
                                                    {start.x, start.y + ImGui::GetFrameHeight()},
                                                    ImGui::GetColorU32(ImGuiCol_SliderGrabActive),
                                                    3);
            ImGui::PopItemFlag();
            if (ImGui::BeginPopupContextItem("Field"))
            {
                if (overridden && ImGui::MenuItem("Revert to prefab"))
                {
                    data    = stored(*inherited);
                    changed = true;
                }
                static FieldJson copied;
                if (ImGui::MenuItem("Copy value"))
                {
                    copied = data;
                    ImGui::SetClipboardText(data.dump().c_str());
                }
                if (ImGui::MenuItem(
                        "Paste value", nullptr, false, copied.contains("type") && copied.at("type") == row.at("type")))
                {
                    data    = copied;
                    changed = true;
                }
                if (ImGui::MenuItem("Reset"))
                {
                    data    = row.at("default");
                    changed = true;
                }
                ImGui::EndPopup();
            }
            if (reset)
            {
                data    = row.at("default");
                changed = true;
            }
            if (changed)
            {
                auto assign = [&](Entity entity, ScriptEntry& item) {
                    if (row.contains("live"))
                        ScriptEngine::Fields(entity.GetUUID(),
                                             item.InstanceID,
                                             item.ClassName,
                                             FieldJson {{name, data.dump()}}.dump().c_str());
                    else
                    {
                        for (auto& alias : row.at("aliases"))
                            item.Fields.erase(alias.get<std::string>());
                        if (data == row.at("default"))
                            item.Fields.erase(name);
                        else
                            item.Fields[name] = data.dump();
                    }
                };
                assign(owner, entry);
                for (auto& peer : peers)
                    peer.Owner.PatchComponent<ScriptComponent>(
                        [&](ScriptComponent& c) { assign(peer.Owner, c.Entries[peer.Slot]); });
            }
            ImGui::PopID();
        }
    }
} // namespace
