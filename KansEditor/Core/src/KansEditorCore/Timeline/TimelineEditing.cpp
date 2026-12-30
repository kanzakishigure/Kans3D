#include "TimelineEditing.h"
#include <yaml-cpp/yaml.h>
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Scene/Scene.h"
#include "Kans3D/Scene/Serialization/SceneSnapshot.h"
#include "Kans3D/Timeline/Import/TimelineImporter.h"
#include "Kans3D/Timeline/TimelineProduct.h"
#include "Kans3D/Timeline/TimelineProperty.h"
#include "KansEditorCore/Assets/AssetDocuments.h"
#include "KansEditorCore/Assets/AssetFields.h"
#include "TimelineScriptFields.h"
#include "TimelineTiming.h"

namespace Kans
{
    std::array<glm::vec3, 3> TimelineTransformValues(const TransformComponent& now, const TransformComponent* base)
    {
        if (!base)
            return {now.Position, now.Rotation, now.Scale};
        const auto delta = JointTransform::FromMatrix(glm::inverse(base->GetTransform()) * now.GetTransform());
        return {delta.Translation, glm::eulerAngles(delta.Rotation), delta.Scale};
    }

    std::map<AssetID, Ref<const TimelineAsset>>
    TimelineDraftTree(AssetManager* assets, std::vector<AssetID> pending, const TimelineResolver& lookup)
    {
        std::map<AssetID, Ref<const TimelineAsset>> drafts;
        std::set<AssetID>                           visited;
        while (!pending.empty())
        {
            const auto id = pending.back();
            pending.pop_back();
            if (!id.IsValid() || !visited.insert(id).second)
                continue;
            if (auto draft = lookup(id))
            {
                for (const auto& [child, type] : TimelineImporter::Inputs(draft->GetData()).ProductsWithDependencies)
                    if (type == AssetType::Timeline)
                        pending.push_back(child);
                drafts[id] = std::move(draft);
            }
            else if (assets)
            {
                const auto registry = assets->GetRegistry();
                if (auto record = registry->Find(id, assets->GetTarget()))
                    for (auto child : record->Metadata.Dependencies)
                        if (auto info = registry->Find(child, assets->GetTarget());
                            info && info->Metadata.Type == AssetType::Timeline)
                            pending.push_back(child);
            }
        }
        return drafts;
    }

    namespace
    {
        using namespace AssetFields;
        template<class T>
        T Loaded(std::variant<T, AssetError> value)
        {
            if (auto error = std::get_if<AssetError>(&value))
                throw std::invalid_argument(error->Message);
            return std::get<T>(std::move(value));
        }

        void ValidateReferences(const TimelineAccess& access, const TimelineData& next, AssetManager* assets)
        {
            const auto inputs = TimelineImporter::Inputs(next);
            for (const auto& [asset, type] : inputs.ProductsWithDependencies)
            {
                if (type == AssetType::Timeline && access.Draft(asset))
                    continue;
                Check(assets != nullptr, "Open the asset registry to verify " + asset.ToString());
                auto record = assets->GetRegistry()->Find(asset, assets->GetTarget());
                Check(record && record->Metadata.Type == type, "Missing timeline asset " + asset.ToString());
                if (type == AssetType::AnimationClip)
                {
                    auto clip = Loaded(assets->Load<AnimationClipAsset>(asset));
                    if (auto issue = TimelineImporter::CheckTrim(next, asset, clip->GetData().Duration))
                        throw std::invalid_argument(issue->Message);
                }
            }
            auto valid = ValidateTimelineTree(
                next,
                next.Subsequences.empty() ? AssetID {} : access.Resolve(access.Path, "Timeline"),
                [&](AssetID child) -> Ref<const TimelineAsset> {
                    if (auto draft = access.Draft(child))
                        return draft;
                    Check(assets != nullptr, "Open the asset registry to verify " + child.ToString());
                    return Loaded(assets->Load<TimelineAsset>(child));
                });
            if (auto error = std::get_if<AssetError>(&valid))
                throw std::invalid_argument(error->Message);
        }

        void ResolveReferences(J& model, const TimelineAccess& access)
        {
            auto resolve = [&](J& item, const char* key, const char* type) {
                if (!item.contains(key))
                    return;
                auto& field = item.at(key);
                Check(field.is_string(), std::string("Choose a ") + type + " path or product ID for " + key);
                const auto& text = field.get_ref<const std::string&>();
                if (!AssetID::FromString(text).IsValid())
                    field = access.Resolve(text, type).ToString();
            };
            if (model.contains("Bindings"))
                for (auto& item : model.at("Bindings"))
                {
                    resolve(item, "Prefab", "Model");
                    resolve(item, "Skeleton", "Skeleton");
                }
            if (model.contains("Properties"))
                for (auto& track : model.at("Properties"))
                    if (track.value("Path", "") == "Camera.Output" && track.contains("Keys"))
                    {
                        for (auto& key : track.at("Keys"))
                        {
                            if (!key.contains("Texture") && key.contains("Value") && key.at("Value").is_string())
                                key["Texture"] = key.at("Value");
                            if (key.contains("Texture"))
                            {
                                if (key.at("Texture") != "")
                                    resolve(key, "Texture", "Texture");
                                key["Value"]         = 0;
                                key["Interpolation"] = "Constant";
                            }
                        }
                    }
                    else if (track.value("Path", "") == "Sprite.Sprite" && track.contains("Keys"))
                        for (auto& key : track.at("Keys"))
                        {
                            if (!key.contains("Sprite") && key.contains("Value") && key.at("Value").is_string())
                                key["Sprite"] = key.at("Value");
                            if (key.contains("Sprite"))
                            {
                                if (key.at("Sprite") != "")
                                    resolve(key, "Sprite", "Sprite");
                                key["Value"]         = 0;
                                key["Interpolation"] = "Constant";
                            }
                        }
            if (model.contains("Subsequences"))
                for (auto& item : model.at("Subsequences"))
                    resolve(item, "Child", "Timeline");
            for (auto key : {"Animations", "Audio", "Patterns"})
                if (model.contains(key))
                    for (auto& track : model.at(key))
                        if (track.contains("Clips"))
                            for (auto& clip : track.at("Clips"))
                            {
                                resolve(clip, "Clip", std::string_view(key) == "Audio" ? "AudioClip" : "AnimationClip");
                                resolve(clip, "Profile", "RetargetProfile");
                                resolve(clip, "Preset", "Timeline");
                            }
        }

        J ScriptKey(const std::filesystem::path& project, Entity entity, const J& model)
        {
            TimelinePropertyTrack track;
            track.Path         = model.at("Path");
            track.FieldType    = model.at("FieldType");
            track.InstanceID   = std::stoull(model.value("InstanceID", "0"));
            const auto choices = TimelineFields::Choices(GeneratedScriptFieldsPath(project));
            auto       field   = TimelineFields::FindField(entity, track, choices);
            Check(field.Slot, "Choose one exposed script instance for " + track.Path);
            const auto& values = entity.GetComponent<ScriptComponent>().Entries.at(field.Number - 1).Fields;
            auto        entry  = values.find(field.Name);
            Check(entry != values.end(), "Set a scene value for " + track.Path + " before keying it");
            const auto stored = J::parse(entry->second);
            Check(stored.at("type") == track.FieldType, "Check the saved field type for " + track.Path);
            auto value = stored.at("value");
            return value.is_boolean() ? J(value.get<bool>() ? 1 : 0) : value;
        }

        TimelineData DefaultTimeline()
        {
            TimelineData data;
            data.Length = 10;
            return data;
        }

        // Keep text that looks like a number or a boolean intact across unrelated edits.
        J Fields(const YAML::Node& node, const std::string& key = {})
        {
            if (node.IsMap())
            {
                J map = J::object();
                for (const auto& entry : node)
                {
                    const auto name = entry.first.as<std::string>();
                    map[name] =
                        Fields(entry.second,
                               (key == "Bindings" || key == "Entities") && entry.second.IsScalar() ? "Binding" : name);
                }
                return map;
            }
            if (node.IsSequence())
            {
                J list = J::array();
                for (const auto& item : node)
                    list.push_back(Fields(item, key == "Bindings" ? "" : key));
                return list;
            }
            if (node.IsNull())
                return nullptr;
            const auto                         text = node.Scalar();
            static const std::set<std::string> strings {"Name",
                                                        "ID",
                                                        "Binding",
                                                        "Members",
                                                        "ExpectedComponents",
                                                        "Path",
                                                        "FieldType",
                                                        "InstanceID",
                                                        "Slot",
                                                        "Joint",
                                                        "Properties",
                                                        "Payload",
                                                        "Method",
                                                        "Bus",
                                                        "SourceID"};
            if (!strings.count(key))
            {
                auto scalar = J::parse(text, nullptr, false);
                if (scalar.is_number() || scalar.is_boolean())
                    return scalar;
            }
            return text;
        }

        J Model(const TimelineData& data)
        {
            auto model = Fields(EncodeTimelineNode(data));
            for (const char* key : {"Patterns", "Geometry", "Subsequences", "Tempo"})
                if (!model.contains(key))
                    model[key] = J::array();
            for (auto& track : model["Patterns"])
                if (!track.contains("Clips"))
                    track["Clips"] = J::array();
            return model;
        }

        void CheckFields(const J& input, const J& output, const std::string& path)
        {
            if (input.is_array() && output.is_array())
            {
                Check(input.size() <= output.size(), "Unexpected items at " + path);
                for (size_t i = 0; i < input.size(); ++i)
                    CheckFields(input[i], output[i], path + "[" + std::to_string(i) + "]");
            }
            if (!input.is_object())
                return;
            for (const auto& [key, value] : input.items())
            {
                if (output.contains(key))
                    CheckFields(value, output.at(key), path + "." + key);
                else if (!((key == "Row" && value == 0) || (key == "SimulationBake" && value == false) ||
                           (key == "SnapshotInterval" && value == 15) || (key == "ReplayBudget" && value == 120) ||
                           (key == "Mask" && value.empty()) || (key == "Entities" && value.empty()) ||
                           (key == "Keys" && value.empty() && output.contains("Source"))))
                    throw std::invalid_argument("Unknown or unused field " + path + "." + key + Suggest(key, output));
            }
        }

        void Frames(J& value, double fps)
        {
            if (value.is_array())
                for (auto& item : value)
                    Frames(item, fps);
            if (!value.is_object())
                return;
            if (value.contains("Frame"))
            {
                Check(value.at("Frame").is_number_integer() && !value.contains("Time") && fps > 0,
                      "Use either an integer Frame or Time in seconds");
                value["Time"] = value.at("Frame").get<double>() / fps;
                value.erase("Frame");
            }
            for (auto& [key, item] : value.items())
                if (key != "Entities" && !(key == "Bindings" && item.is_object()))
                    Frames(item, fps);
        }

        void RetimeRange(TimelineData& data, const J& range)
        {
            const double length  = data.Length;
            const J      options = {{"from", 0},
                                    {"to", length},
                                    {"offset", 0},
                                    {"fromFrame", 0},
                                    {"toFrame", 0},
                                    {"offsetFrames", 0},
                                    {"scale", 1},
                                    {"tracks", J::array()}};
            Check(range.is_object(), "Write range with from, to, offset in seconds and a positive scale");
            for (const auto& key : range.items())
                Check(options.contains(key.key()), "Unknown range field " + key.key() + Suggest(key.key(), options));
            auto seconds = [&](const char* key, const char* frames, double fallback) {
                if (!range.contains(frames))
                    return range.value(key, fallback);
                Check(!range.contains(key) && range.at(frames).is_number_integer() && data.FrameRate > 0,
                      std::string("Use either seconds in ") + key + " or whole frames in " + frames);
                return range.at(frames).get<double>() / data.FrameRate;
            };
            const auto from = seconds("from", "fromFrame", 0), to = seconds("to", "toFrame", length);
            const auto offset = seconds("offset", "offsetFrames", 0), scale = range.value("scale", 1.);
            Check(from >= 0 && to >= 0 && from < to + 1e-6 && to < length + 1e-6 && scale > 0 && std::isfinite(scale) &&
                      std::isfinite(offset),
                  "Use 0 <= from <= to <= Length, a finite offset and a positive scale");
            auto tracks    = range.value("tracks", std::vector<std::string> {});
            J    available = J::object();
            auto selected  = [&](const std::string& path) {
                available[path] = true;
                return tracks.empty() || std::find(tracks.begin(), tracks.end(), path) != tracks.end();
            };
            auto inside  = [&](double time) { return time > from - 1e-6 && time < to + 1e-6; };
            auto mapTime = [&](double time) { return from + offset + (time - from) * scale; };
            auto change  = [&](auto& item) {
                double time = TimelineTiming::ItemTime(item);
                if (inside(time))
                {
                    TimelineTiming::Retime(item, mapTime(time), scale);
                    Check(TimelineTiming::ItemTime(item) >= 0 && TimelineTiming::ItemEnd(item) <= length,
                          "Item outside the timeline. Extend Length or reduce the range change");
                }
            };
            auto list = [&](auto& items) {
                for (auto& item : items)
                    change(item);
            };
            auto chronological = [&](auto& items) {
                list(items);
                std::stable_sort(items.begin(), items.end(), [](auto& a, auto& b) {
                    return TimelineTiming::ItemTime(a) < TimelineTiming::ItemTime(b);
                });
            };
            auto curve = [&](TimelineCurve& values) {
                chronological(values.Keys);
                for (size_t i = 1; i < values.Keys.size(); ++i)
                    Check(values.Keys[i].Time > values.Keys[i - 1].Time,
                          "Two keys would coincide. Choose another offset or scale");
            };
            auto each = [&](const std::string& name, auto& items, auto apply) {
                for (size_t i = 0; i < items.size(); ++i)
                    if (selected(name + "[" + std::to_string(i) + "]"))
                        apply(items[i]);
            };
            each("Bindings", data.Bindings, [&](auto& binding) {
                auto& lifetime = binding.Lifetime;
                if (binding.Kind == TimelineBindingKind::Spawnable && inside(lifetime.Start))
                {
                    lifetime.Start = mapTime(lifetime.Start);
                    if (lifetime.End > 0)
                        lifetime.End = mapTime(lifetime.End);
                }
            });
            each("Transforms", data.Transforms, [&](auto& t) {
                curve(t.Position);
                curve(t.Rotation);
                curve(t.Scale);
            });
            each("Properties", data.Properties, [&](auto& t) { curve(t.Curve); });
            each("Activations", data.Activations, [&](auto& t) { list(t.Ranges); });
            each("Spaces", data.Spaces, [&](auto& t) { chronological(t.Keys); });
            each("Animations", data.Animations, [&](auto& t) { list(t.Clips); });
            each("Audio", data.Audio, [&](auto& t) { chronological(t.Clips); });
            each("Patterns", data.Patterns, [&](auto& t) { list(t.Clips); });
            each("Particles", data.Particles, [&](auto& t) {
                chronological(t.Sections);
                for (auto& parameter : t.Parameters)
                    curve(parameter.Curve);
            });
            each("Subsequences", data.Subsequences, change);
            each("Geometry", data.Geometry, change);
            each("CameraCuts", data.CameraCuts, change);
            if (selected("Events"))
                chronological(data.Events);
            if (selected("Tempo"))
                chronological(data.Tempo);
            if (selected("Warp"))
                curve(data.Warp);
            if (data.Fade && selected("Fade"))
                curve(data.Fade->Curve);
            for (const auto& path : tracks)
                Check(available.contains(path), "Unknown track " + path + Suggest(path, available));
        }

        Field TimelineField(J& model, const std::string& path, bool writing, double fps)
        {
            auto close = path.find_first_of(']');
            while (close != path.npos && close > 0 && path[close - 1] != 's' && path[close - 1] != 'f')
                close = path.find(']', close + 1);
            if (close != path.npos && close + 1 < path.size())
            {
                auto key = TimelineField(model, path.substr(0, close + 1), false, fps);
                return Find(model,
                            path.substr(0, path.rfind('[', close) + 1) + std::to_string(key.Index) + path.substr(close),
                            writing,
                            "timeline");
            }
            if (path.size() < 4 || path.back() != ']' || (path[path.size() - 2] != 's' && path[path.size() - 2] != 'f'))
                return Find(model, path, writing, "timeline");
            const auto open = path.rfind('[');
            Check(open != path.npos && open < path.size() - 2, "Choose a key by seconds [1.5s] or frame [45f]");
            const bool frames = path[path.size() - 2] == 'f';
            double     time   = 0;
            const auto end    = path.data() + path.size() - 2;
            auto       parsed = std::from_chars(path.data() + open + 1, end, time);
            Check(parsed.ec == std::errc {} && parsed.ptr == end && std::isfinite(time) &&
                      (!frames || std::trunc(time) == time),
                  "Choose a key by seconds [1.5s] or frame [45f]");
            if (frames)
                time /= fps;
            auto  field = Find(model, path.substr(0, open), false, "timeline");
            auto& list  = *field.Value;
            Check(list.is_array(), "Choose a key list at " + path);
            size_t match = SIZE_MAX;
            for (size_t i = 0; i < list.size(); ++i)
                if (list[i].contains("Time") && std::abs(list[i].at("Time").get<double>() - time) < 1e-6)
                {
                    Check(match == SIZE_MAX, "Ambiguous key at " + path + ". Use a zero-based index");
                    match = i;
                }
            Check(match != SIZE_MAX, "No key at " + path + ". Use add with Time or Frame");
            field.Index  = match;
            field.Parent = &list;
            field.Value  = &list.at(match);
            return field;
        }

        void SelectRange(J& list, const J& args)
        {
            const auto from = args.value("from", 0.0), to = args.value("to", std::numeric_limits<double>::infinity());
            const auto stride = args.value("stride", 1LL);
            Check(list.is_array() && from <= to && stride > 0 &&
                      (!args.contains("stride") || args.at("stride").is_number_integer()),
                  "Choose a key or clip list, from <= to in seconds and a positive integer stride");
            J      selected = J::array();
            size_t index    = 0;
            for (auto& item : list)
            {
                Check(item.contains("Time") || item.contains("Start"), "Choose a list with Time or Start and End");
                auto start = item.contains("Time") ? item.at("Time").get<double>() : item.at("Start").get<double>();
                if (start < to + 1e-6 && item.value("End", start) > from - 1e-6 && index++ % stride == 0)
                    selected.push_back(std::move(item));
            }
            list = std::move(selected);
        }
    } // namespace

    namespace
    {
        Entity PlayerEntity(Scene& scene, const std::string& ref)
        {
            auto owner = ResolveToolEntity(scene, ref);
            Check(owner.HasComponent<TimelinePlayerComponent>(), ref + " needs TimelinePlayerComponent");
            return owner;
        }

        J ReadProperty(Scene&                          scene,
                       Entity                          owner,
                       const std::string&              binding,
                       const std::string&              path,
                       bool                            relative = false,
                       const std::function<J(Entity)>& script   = {})
        {
            Entity entity;
            if (!MaterialParameterPath(path))
            {
                auto& bindings = owner.GetComponent<TimelinePlayerComponent>().Bindings;
                auto  found    = bindings.find(binding);
                Check(found != bindings.end(),
                      "Bind " + binding + " on " + owner.GetComponent<TagComponent>().Tag + " first");
                entity = scene.GetEntityByUUID(found->second);
                Check(bool(entity), "Deleted target for " + binding + ". Bind an existing entity");
            }
            if (path.rfind("Script/", 0) == 0 && script)
                return script(entity);
            if (relative)
            {
                const auto& now                        = entity.GetComponent<TransformComponent>();
                const auto [position, rotation, scale] = TimelineTransformValues(now, &now);
                const auto& v                          = path == "Transform.Position" ? position :
                                                         path == "Transform.Rotation" ? rotation :
                                                                                        scale;
                return J::array({v.x, v.y, v.z});
            }
            glm::vec4 value {};
            int       width = 0;
            Check(TimelineProperty(scene, entity, path, value, false, &width) &&
                      TimelineProperty(scene, entity, path, value, false),
                  "Cannot read " + binding + "." + path + ". Choose a property from describe timeline");
            if (path == "Camera.Output")
            {
                auto output = entity.GetComponent<CameraComponent>().Output;
                return output.IsValid() ? output.ToString() : "";
            }
            if (path == "Sprite.Sprite")
            {
                auto sprite = entity.GetComponent<SpriteRendererComponent>().Sprite;
                return sprite.IsValid() ? sprite.ToString() : "";
            }
            J lanes = J::array();
            for (int i = 0; i < width; ++i)
                lanes.push_back(value[i]);
            return width == 1 ? lanes.at(0) : lanes;
        }

        void EvaluateSamples(Scene&                scene,
                             AssetManager*         assets,
                             const TimelineData&   data,
                             const J&              args,
                             J&                    result,
                             const TimelineAccess& access)
        {
            auto copy = CreateRef<Scene>();
            copy->Restore(scene.Capture());
            copy->SetPrefabAssetManager(assets ? assets : scene.GetAssetManager());
            auto  owner      = PlayerEntity(*copy, args.at("player").get<std::string>());
            auto  source     = CreateRef<TimelineAsset>(data);
            auto& component  = owner.GetComponent<TimelinePlayerComponent>();
            component.Source = source;
            TimelinePlayer       player(*copy, owner.GetUUID(), source);
            std::vector<AssetID> children;
            for (const auto& [id, type] : TimelineImporter::Inputs(data).ProductsWithDependencies)
                if (type == AssetType::Timeline)
                    children.push_back(id);
            player.Timelines   = TimelineDraftTree(assets, std::move(children), access.Draft);
            const auto& fields = args.at("fields");
            Check(fields.is_array() && !fields.empty(), "Choose fields with Binding and Path");
            std::vector<std::tuple<UUID, const TimelinePropertyTrack*, glm::vec4>> samples;
            player.PreviewField = [&](UUID target, const TimelinePropertyTrack& track, glm::vec4 v) {
                samples.emplace_back(target, &track, v);
            };
            result["samples"] = J::array();
            for (const auto& sample : args.at("samples"))
            {
                double time = sample.at("time").get<double>();
                Check(time >= 0 && time <= data.Length, "Choose sample times in seconds from zero through Length");
                samples.clear();
                if (!player.Evaluate(time))
                    throw std::invalid_argument(player.Error() ? player.Error()->Message :
                                                                 "Timeline assets are unavailable");
                J row = {{"time", time}, {"values", J::array()}};
                for (const auto& field : fields)
                {
                    const auto path    = field.at("Path").get<std::string>();
                    auto       preview = [&](Entity target) {
                        J value;
                        for (const auto& [id, track, v] : samples)
                            if (id == target.GetUUID() && track->Path == path)
                            {
                                const auto slot = TimelineFields::Slot(target, *track).Slot;
                                Check(slot, "Choose a unique script instance for " + path);
                                if (field.contains("InstanceID") && field.at("InstanceID") != std::to_string(slot))
                                    continue;
                                Check(value.is_null(), "Specify InstanceID for " + path);
                                const auto width = TimelineFields::FieldWidth(track->FieldType);
                                if (width == 1)
                                    value = v.x;
                                else
                                    for (int i = 0; i < width; ++i)
                                        value.push_back(v[i]);
                            }
                        Check(!value.is_null(), "No active script keys for " + path);
                        return value;
                    };
                    row["values"].push_back(
                        ReadProperty(*copy, owner, field.value("Binding", ""), path, false, preview));
                }
                result["samples"].push_back(std::move(row));
            }
            player.Stop();
        }

        void CheckTarget(Scene& scene, const TimelineData& data, const std::string& id, Entity target)
        {
            J                      choices = J::object();
            const TimelineBinding* binding = nullptr;
            for (const auto& item : data.Bindings)
                if (item.Kind == TimelineBindingKind::Possessable)
                {
                    choices[item.ID] = item.Name;
                    if (item.ID == id)
                        binding = &item;
                }
            Check(binding, "Choose a possessable binding ID. Unknown binding " + id + Suggest(id, choices));
            auto need = [&](const std::string& component) {
                Check(TimelineHasComponent(target, component),
                      id + " needs " + component + " on " + target.GetComponent<TagComponent>().Tag);
            };
            for (const auto& name : binding->ExpectedComponents)
                need(name);
            for (const auto& cut : data.CameraCuts)
                if (cut.Binding == id)
                    need("CameraComponent");
            for (const auto& track : data.Particles)
                if (track.Binding == id)
                    need("ParticleSystemComponent");
            for (const auto& track : data.Geometry)
                if (track.Binding == id)
                    Check(target.HasComponent<GeometryCacheComponent>(), id + " needs a GeometryCacheComponent");
            for (const auto& track : data.Animations)
                if (track.Binding == id && track.Sprites)
                    Check(target.HasComponent<SpriteAnimatorComponent>(), id + " needs a Sprite Animator");
                else if (track.Binding == id && !binding->Skeleton.IsValid())
                    Check(target.HasComponent<AnimatorComponent>() || target.HasComponent<ModelPoseComponent>() ||
                              target.HasComponent<IKComponent>() || target.HasComponent<ShapeKeysComponent>() ||
                              target.HasComponent<PrefabInstanceComponent>() || target.HasComponent<MeshComponent>(),
                          id + " needs an animator, a rigged model or a skeleton on its binding");
            auto property = [&](const std::string& path) {
                glm::vec4 value {};
                if (!TimelineProperty(scene, target, path, value, false))
                {
                    J paths = J::object();
                    for (const auto& name : TimelinePropertyPaths())
                        paths[name] = true;
                    throw std::invalid_argument(id + " needs a target with " + path +
                                                (paths.contains(path) ? "" : Suggest(path, paths)));
                }
            };
            for (const auto& track : data.Properties)
                if (track.Binding == id)
                {
                    if (!track.FieldType.empty())
                        Check(TimelineFields::Slot(target, track).Slot != 0,
                              id + " needs a unique script instance for " + track.Path);
                    else
                        property(track.Path);
                }
            for (const auto& track : data.Patterns)
                if (std::find(track.Members.begin(), track.Members.end(), id) != track.Members.end())
                    property(track.Path);
        }
    } // namespace

    void CheckTimelineBinding(Scene&                    scene,
                              AssetID                   timeline,
                              const std::string&        id,
                              Entity                    target,
                              const std::function<J()>& rows,
                              const AssetDocuments*     documents)
    {
        if (!timeline.IsValid())
            return;
        if (rows)
            for (const auto& row : rows())
                if (row.at("id") == timeline.ToString())
                {
                    if (row.contains("timelineDraft"))
                        return CheckTarget(scene,
                                           DecodeTimelineNode(YAML::Load(row.at("timelineDraft").get<std::string>())),
                                           id,
                                           target);
                    if (documents && documents->Resolve)
                    {
                        AssetPath path(std::filesystem::u8path(row.at("source_path").get<std::string>()));
                        if (auto* doc = documents->Find(documents->Resolve(path)); doc && doc->Dirty())
                            return CheckTarget(scene, DecodeTimelineNode(YAML::Load(doc->Current)), id, target);
                    }
                    break;
                }
        auto* assets = documents && documents->Assets ? documents->Assets() : scene.GetAssetManager();
        Check(assets, "Open the project to check timeline " + timeline.ToString());
        CheckTarget(scene, Loaded(assets->Load<TimelineAsset>(timeline))->GetData(), id, target);
    }

    void CheckBindingNames(const TimelineData& data, const std::string& source)
    {
        // Older sources allowed names to overlap IDs. Preserve existing pairs on unrelated edits.
        std::set<std::string> ids;
        for (const auto& binding : data.Bindings)
            ids.insert(binding.ID);
        std::optional<TimelineData> original;
        for (const auto& binding : data.Bindings)
            if (binding.Name != binding.ID && ids.count(binding.Name))
            {
                if (!original)
                    original = DecodeTimelineNode(YAML::Load(source));
                const auto& previous = original->Bindings;
                if (std::none_of(previous.begin(),
                                 previous.end(),
                                 [&](const auto& b) { return b.ID == binding.ID && b.Name == binding.Name; }) ||
                    std::none_of(previous.begin(), previous.end(), [&](const auto& b) { return b.ID == binding.Name; }))
                    throw std::runtime_error("The name " + binding.Name + " matches another binding's ID.");
            }
    }

    std::string TimelineSnapshot(const std::string& disk)
    {
        return TimelineImporter::SerializeSource(DecodeTimelineNode(YAML::Load(disk)));
    }

    J DescribeTimeline()
    {
        return {
            {"kind", "timeline"},
            {"defaults", Model(DefaultTimeline())},
            {"properties", TimelinePropertyPaths()},
            {"keys",
             "For Sprite.Sprite set Sprite to a product ID or path, or an empty string to clear it. "
             "Write a list to Properties[0].Keys or Transforms[0].Position. Use Time in seconds or Frame, Value, "
             "Interpolation (Constant, Linear, Bezier), InTangent and OutTangent. Read with from, to and stride. "
             "Use Keys[1s] or Keys[30f] to edit a key by time. Add {Time, Current: player name} for the scene value."},
            {"simulate", "Supply player (name or ID), fields [{Binding,Path}] and samples [{time}] in seconds."},
            {"range",
             "Write range with {from,to,offset,scale,tracks}. Seconds or fromFrame, toFrame, offsetFrames. Inclusive, "
             "anchored at from. Select clips "
             "by start. Omit tracks for all or list paths like Properties[0]."},
            {"binding",
             "Add {ID, Name} to Bindings. Insert the ID and target entity into TimelinePlayerComponent.Bindings."}};
    }

    std::optional<std::string> TimelineTool(const TimelineAccess&        access,
                                            Scene*                       scene,
                                            AssetManager*                assets,
                                            const std::filesystem::path& project,
                                            const std::string&           op,
                                            const J&                     args,
                                            const std::string&           current,
                                            J&                           result)
    {
        if (op == "describe")
        {
            result = DescribeTimeline();
            return {};
        }
        if (op == "create")
        {
            Check(!args.contains("source"), "Use duplicate to copy a timeline");
            return TimelineImporter::SerializeSource(DefaultTimeline());
        }
        auto data = DecodeTimelineNode(YAML::Load(current));
        if (op == "save" || op == "validate")
        {
            ValidateReferences(access, data, assets);
            result["valid"] = true;
            return {};
        }
        if (op == "simulate")
        {
            Check(scene && args.contains("player") && args.contains("fields"),
                  "Open a scene and supply player, fields and samples");
            EvaluateSamples(*scene, assets, data, args, result, access);
            return {};
        }
        auto model = Model(data);
        if (op == "timeline_tracks")
        {
            const double t = TimelineMap(data.Warp, std::clamp(args.value("seconds", 0.), 0., data.Length));
            result         = {{"Properties", J::array()}, {"Fade", nullptr}, {"changed", false}};
            for (size_t i = 0; i < data.Properties.size(); ++i)
            {
                const auto& track = data.Properties[i];
                if (track.FieldType.empty())
                    continue;
                auto item = model["Properties"][i];
                if (args.contains("seconds") && !track.Curve.Keys.empty())
                {
                    auto v         = track.Sample(t);
                    item["sample"] = {v.x, v.y, v.z, v.w};
                }
                result["Properties"].push_back(item);
            }
            if (data.Fade)
            {
                result["Fade"] = model.at("Fade");
                if (args.contains("seconds"))
                    result["Fade"]["sample"] = std::clamp(data.Fade->Curve.Sample(t).x, 0.f, 1.f);
            }
            return {};
        }
        if (op == "timeline_fade_set" || op == "timeline_script_set")
        {
            const bool remove = args.contains("remove");
            Check(remove != args.contains("track"), "Supply either track or remove");
            const auto& input  = args.at(remove ? "remove" : "track");
            std::string action = remove ? "remove" : "write";
            J           edit   = {{"path", "Fade"}, {"value", input}};
            if (!remove)
                Check(input.contains("Keys") && input.at("Keys").is_array(), "Supply a Keys array");
            if (op == "timeline_script_set")
            {
                Check(input.at("Path").get<std::string>().rfind("Script/", 0) == 0, "Choose a script field");
                auto&  list = model.at("Properties");
                size_t i    = 0;
                for (; i < list.size(); ++i)
                    if (list[i].at("Path") == input.at("Path") && list[i].at("Binding") == input.at("Binding") &&
                        list[i].value("InstanceID", "") == input.value("InstanceID", ""))
                        break;
                Check(!remove || i < list.size(), "No matching script track");
                if (i == list.size())
                    action = "add";
                edit["path"] = i == list.size() ? "Properties" : "Properties[" + std::to_string(i) + "]";
            }
            else
                Check(!remove || input == true, "Use remove=true to remove Fade");
            auto text         = TimelineTool(access, scene, assets, project, action, edit, current, result);
            result["changed"] = text && *text != current;
            return text;
        }
        const auto path = args.value("path", "timeline");
        Check(!path.empty(), "Choose timeline or a field such as Properties[0].Keys");
        if (op == "write" && path == "range")
        {
            RetimeRange(data, args.at("value"));
            ValidateReferences(access, data, assets);
            return TimelineImporter::SerializeSource(data);
        }
        auto  field  = TimelineField(model, path, op == "write", data.FrameRate);
        auto& target = *field.Value;
        if (op == "read")
        {
            if (args.contains("from") || args.contains("to") || args.contains("stride"))
                SelectRange(target, args);
            result["value"] = std::move(target);
            return {};
        }
        if (op == "remove")
        {
            Check(field.Parent, "Choose a field or list item to remove");
            if (field.Parent->is_array())
                field.Parent->erase(field.Index);
            else
                field.Parent->erase(field.Key);
        }
        else if (op == "reorder")
            MoveItem(target, args);
        else
        {
            Check(op == "add" || op == "write", "Use read, write, add, remove or reorder for timeline fields");
            auto value = args.at("value");
            if (value.contains("Current"))
            {
                Check(scene && op == "add" && field.Parent &&
                          (field.Parent->contains("Binding") || field.Parent->contains("Path")) &&
                          (field.Key == "Keys" || field.Key == "Position" || field.Key == "Rotation" ||
                           field.Key == "Scale"),
                      "Open a scene and add a current key to a property or transform curve");
                const auto& track = *field.Parent;
                auto        owner = PlayerEntity(*scene, value.at("Current").get<std::string>());
                auto property = field.Key == "Keys" ? track.at("Path").get<std::string>() : "Transform." + field.Key;
                Check(!value.contains("Value"), "Supply either Current or Value");
                value["Value"] = ReadProperty(*scene,
                                              owner,
                                              track.value("Binding", ""),
                                              property,
                                              field.Key != "Keys" && track.value("Relative", false),
                                              [&](Entity entity) { return ScriptKey(project, entity, track); });
                if (track.value("FieldType", "") == "int" || track.value("FieldType", "") == "bool")
                    value["Interpolation"] = "Constant";
                if (property == "Sprite.Sprite")
                    value["Sprite"] = value["Value"];
                value.erase("Current");
            }
            Frames(value, path == "timeline" ? value.value("FrameRate", 30.0) : data.FrameRate);
            if (op == "add")
            {
                Check(target.is_array(), "Choose a list to add to at " + path);
                if (value.contains("Time"))
                {
                    double time = value.at("Time").get<double>();
                    auto   pos  = std::find_if(target.begin(), target.end(), [&](const J& item) {
                        return item.at("Time").get<double>() >= time;
                    });
                    target.insert(pos, value);
                }
                else
                    target.push_back(value);
            }
            else if (target.contains("Time") && target.contains("Value") && value.is_object())
                target.update(value);
            else
                target = std::move(value);
        }
        try
        {
            ResolveReferences(model, access);
            auto edited = DecodeTimelineNode(YAML::Load(model.dump()));
            CheckBindingNames(edited, current);
            auto normalized = Model(edited);
            CheckFields(model, normalized, "timeline");
            std::optional<std::vector<TimelineFields::FieldChoice>> choices;
            for (const auto& track : edited.Properties)
                if (!track.FieldType.empty() &&
                    std::none_of(data.Properties.begin(), data.Properties.end(), [&](const auto& saved) {
                        return saved.Path == track.Path && saved.FieldType == track.FieldType &&
                               saved.Binding == track.Binding && saved.InstanceID == track.InstanceID;
                    }))
                {
                    if (!choices)
                        choices = TimelineFields::Choices(GeneratedScriptFieldsPath(project));
                    Check(!TimelineFields::FindField({}, track, *choices).Name.empty(),
                          "Check field exposure and type for " + track.Path);
                }
            ValidateReferences(access, edited, assets);
            return TimelineImporter::SerializeSource(edited);
        }
        catch (const std::exception& error)
        {
            throw std::invalid_argument(path + ": " + error.what());
        }
    }
} // namespace Kans
