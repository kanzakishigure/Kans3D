// Additional rows for RenderProperty. A list reserves four operations before its fields.
struct ScriptText
{
    const char* Bytes;
    int         Length;
    float       Weight;
    double      Number = 0;
};

template<class Native, bool Notify = true, class Edit>
void EditSettings(Entity e, Edit edit)
{
    auto apply = [&](Native& c) { edit(c); };
    if constexpr (Notify)
        e.PatchComponent<Native>(apply);
    else
        apply(e.GetComponent<Native>());
}

template<class Native, class T>
bool Setting(Entity e, T& member, void* data, bool write, bool reset = false)
{
    if constexpr (std::is_same_v<T, std::optional<AssetID>>)
    {
        auto value = member.value_or(AssetID {});
        if (TransferRenderValue(value, data, write))
            EditSettings<Native>(e, [&](auto&) {
                if (value.IsValid())
                    member = value;
                else
                    member.reset();
            });
    }
    else if constexpr (std::is_same_v<T, std::string>)
    {
        auto& text = *static_cast<ScriptText*>(data);
        if (!write)
            text = {member.data(), int(member.size()), 0};
        else if (std::string_view(text.Bytes, text.Length) != member)
            EditSettings<Native>(e, [&](auto&) { member.assign(text.Bytes, text.Length); });
    }
    else
    {
        // Like timeline IK tracks, these values are consumed by the next pose evaluation.
        // Publishing a transform change here would dirty every descendant before the pose changes.
        constexpr bool poseInput = std::is_same_v<Native, IKComponent> && !std::is_same_v<T, AssetID>;
        auto value = member;
        if (TransferRenderValue(value, data, write))
            EditSettings<Native, !poseInput>(e, [&](auto& c) {
                if constexpr (std::is_same_v<T, AssetID> && std::is_same_v<Native, AudioSourceComponent>)
                    ScriptEngine::GetSceneContext()->StopAudioSource(e);
                if constexpr (std::is_same_v<T, AssetID> && std::is_same_v<Native, MusicSetPlayerComponent>)
                    ScriptEngine::GetSceneContext()->StopMusicSet(e);
                if constexpr (std::is_same_v<T, AssetID> && std::is_same_v<Native, TimelinePlayerComponent>)
                    if (c.Player)
                        c.Player->Stop();
                member = value;
                if constexpr (std::is_same_v<Native, ClothComponent> || std::is_same_v<Native, SpringBoneComponent>)
                    if (reset)
                        c.Reset();
                if constexpr (std::is_same_v<T, AssetID>)
                {
                    if constexpr (std::is_same_v<Native, GeometryCacheComponent>)
                    {
                        c.Product.reset();
                        c.Runtime.reset();
                    }
                    if constexpr (std::is_same_v<Native, RagdollComponent>)
                        c.Source.reset();
                    if constexpr (std::is_same_v<Native, IKComponent>)
                    {
                        c.SkeletonSource.reset();
                        c.Runtime.reset();
                    }
                    if constexpr (std::is_same_v<Native, ShapeKeysComponent>)
                    {
                        if (&member == &c.Skeleton)
                            c.SkeletonSource.reset();
                        else
                            c.ExpressionSource.reset();
                    }
                    if constexpr (std::is_same_v<Native, AnimatorComponent>)
                    {
                        c.Player.reset();
                        if (&member == &c.Controller)
                            c.ControllerSource.reset();
                        if (&member == &c.Skeleton)
                            c.SkeletonSource.reset();
                    }
                    if constexpr (std::is_same_v<Native, TimelinePlayerComponent>)
                    {
                        c.Source.reset();
                        c.Player.reset();
                    }
                }
            });
    }
    return true;
}

template<class Native, class T>
bool SettingList(Entity e, std::vector<T>& list, unsigned op, void* data, size_t index, bool reset = false)
{
    auto changed = [&](auto& c) {
        if constexpr (std::is_same_v<Native, SpringBoneComponent>)
            if (reset)
                c.Reset();
    };
    auto& arg = *static_cast<int*>(data);
    if (op == 0)
        arg = int(list.size());
    else if (op == 1)
    {
        arg = int(list.size());
        if constexpr (std::is_same_v<Native, VehicleComponent>)
        {
            if constexpr (std::is_same_v<T, VehicleWheel>)
            {
                if (list.size() >= 19)
                    return false;
            }
            if constexpr (std::is_same_v<T, VehicleAntiRollBar>)
            {
                if (list.size() >= 20 || e.GetComponent<Native>().Wheels.size() < 2)
                    return false;
            }
            if constexpr (std::is_same_v<T, float>)
            {
                if (list.size() >= 28)
                    return false;
            }
        }
        EditSettings<Native>(e, [&](auto& c) {
            changed(c);
            if constexpr (std::is_same_v<Native, VehicleComponent> && std::is_same_v<T, float>)
                list.push_back(1.f);
            else
                list.emplace_back();
        });
    }
    else if (index >= list.size())
        return false;
    else if (op == 2)
    {
        if constexpr (std::is_same_v<Native, VehicleComponent> &&
                      (std::is_same_v<T, VehicleWheel> || std::is_same_v<T, float>))
            if (list.size() == 1)
                return false;
        EditSettings<Native>(e, [&](auto& c) {
            changed(c);
            if constexpr (std::is_same_v<T, VehicleWheel>)
            {
                auto& bars = c.AntiRollBars;
                bars.erase(std::remove_if(bars.begin(), bars.end(), [&](const auto& bar) {
                    return bar.WheelA == index || bar.WheelB == index;
                }), bars.end());
                for (auto& bar : c.AntiRollBars)
                {
                    if (bar.WheelA > index)
                        --bar.WheelA;
                    if (bar.WheelB > index)
                        --bar.WheelB;
                }
            }
            list.erase(list.begin() + index);
        });
    }
    else if (size_t(arg) >= list.size())
        return false;
    else if (size_t(arg) != index)
        EditSettings<Native>(e, [&](auto& c) {
            changed(c);
            if constexpr (std::is_same_v<T, VehicleWheel>)
            {
                auto remap = [&](uint32_t& wheel) {
                    if (wheel == index)
                        wheel = uint32_t(arg);
                    else if (index < wheel && wheel <= uint32_t(arg))
                        --wheel;
                    else if (uint32_t(arg) <= wheel && wheel < index)
                        ++wheel;
                };
                for (auto& bar : c.AntiRollBars)
                {
                    remap(bar.WheelA);
                    remap(bar.WheelB);
                }
            }
            auto from = list.begin() + index;
            auto to   = list.begin() + arg;
            if (from < to)
                std::rotate(from, from + 1, to + 1);
            else
                std::rotate(to, from, from + 1);
        });
    return true;
}

// Sample columns follow their driver inputs and outputs, including sparse samples.
template<class T, class Columns>
bool PoseColumns(Entity e, PoseDriver& driver, std::vector<T>& list, unsigned op, void* data, size_t index, Columns columns)
{
    const auto oldSize = list.size();
    if (!SettingList<PoseDriverComponent>(e, list, op, data, index))
        return false;
    if (op == 0 || (op == 3 && index == size_t(*static_cast<int*>(data))))
        return true;
    for (auto& sample : driver.Samples)
    {
        auto& values = sample.*columns;
        values.resize(oldSize);
        if (op == 1)
            values.emplace_back();
        else if (op == 2)
            values.erase(values.begin() + index);
        else
        {
            auto from = values.begin() + index;
            auto to = values.begin() + *static_cast<int*>(data);
            if (from < to)
                std::rotate(from, from + 1, to + 1);
            else
                std::rotate(to, from, from + 1);
        }
    }
    return true;
}

// The count slot is read as an integer. Writing a name inserts a zero-valued entry.
// Maps keep their native key order and never replace an existing value on Add.
template<class Native, class Map>
bool NamedSettings(Entity e, Map& entries, void* data, bool write)
{
    if (!write)
    {
        *static_cast<int*>(data) = int(entries.size());
        return true;
    }
    const auto& text = *static_cast<ScriptText*>(data);
    std::string name(text.Bytes, text.Length);
    if (name.empty() || entries.find(name) != entries.end())
        return false;
    using Value = typename Map::mapped_type;
    EditSettings<Native>(e, [&](auto&) { entries.emplace(std::move(name), Value(0)); });
    return true;
}

bool ShapeWeight(Entity e, uint32_t field, void* data, bool write, size_t index)
{
    using Native  = ShapeKeysComponent;
    auto& c       = e.GetComponent<Native>();
    auto& weights = c.Weights;
    if (field == 80)
        return NamedSettings<Native>(e, weights, data, write);
    if (field == 81 || field == 82)
    {
        auto&            text = *static_cast<ScriptText*>(data);
        std::string_view name(text.Bytes, text.Length);
        if (field == 82)
        {
            auto copy = c;
            if (!copy.ApplyPreset(std::string(name), text.Weight))
                return false;
            if (copy.Weights != weights)
                EditSettings<Native>(e, [&](auto&) { weights.swap(copy.Weights); });
            return true;
        }
        auto it = std::find_if(weights.begin(), weights.end(), [&](auto& entry) { return entry.first == name; });
        if (!write)
            text.Weight = it == weights.end() ? 0 : it->second;
        else if (it == weights.end())
            EditSettings<Native>(e, [&](auto&) { weights.emplace(name, text.Weight); });
        else if (it->second != text.Weight)
            EditSettings<Native>(e, [&](auto&) { it->second = text.Weight; });
        return true;
    }
    if (index >= weights.size())
        return false;
    auto it = std::next(weights.begin(), index);
    if (field == 83)
        return Setting<Native>(e, it->second, data, write);
    if (field == 84)
        *static_cast<ScriptText*>(data) = {it->first.data(), int(it->first.size()), 0};
    else if (field == 85)
        EditSettings<Native>(e, [&](auto&) { weights.erase(it); });
    else
        return false;
    return true;
}

template<class Native>
bool ColliderSettings(Entity e, Native& c, unsigned field, void* data, bool write, int index)
{
    if constexpr (std::is_same_v<Native, MeshColliderComponent>)
        if (field == 9)
            return Setting<Native>(e, c.Shape.Mesh, data, write);
    if (field == 51)
        return index < 3 && Setting<Native>(e, c.Material.Values.Acoustics.Absorption[index], data, write);
    if (field == 52)
        return index < 3 && Setting<Native>(e, c.Material.Values.Acoustics.Transmission[index], data, write);
    if (field == 53)
        return Setting<Native>(e, c.Material.Values.Acoustics.Scattering, data, write);
    switch (field)
    {
        case 1:
            return Setting<Native>(e, c.Density, data, write);
        case 2:
            return Setting<Native>(e, c.Material.Asset, data, write);
        case 3:
            return Setting<Native>(e, c.Material.UseDefault, data, write);
        case 4:
            return Setting<Native>(e, c.Material.Values.StaticFriction, data, write);
        case 5:
            return Setting<Native>(e, c.Material.Values.DynamicFriction, data, write);
        case 6:
            return Setting<Native>(e, c.Material.Values.Restitution, data, write);
        case 7:
            return Setting<Native>(e, c.Material.Values.FrictionCombine, data, write);
        case 8:
            return Setting<Native>(e, c.Material.Values.RestitutionCombine, data, write);
        default:
            return false;
    }
}
