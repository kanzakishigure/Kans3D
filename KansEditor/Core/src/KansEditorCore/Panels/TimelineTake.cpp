#include "TimelineTake.h"
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Physics/Motion/RigidBake.h"
#include "Kans3D/Timeline/Import/TimelineImporter.h"
#include "Kans3D/Timeline/TimelineProperty.h"

namespace Kans
{
    // Split at the worst original sample, so every accepted segment is checked
    // against all its input frames, even after many adjacent keys disappear.
    void TimelineTake::Reduce(TimelineCurve& curve, float tolerance, bool relative)
    {
        auto& keys = curve.Keys;
        if (keys.size() < 3 || tolerance <= 0)
            return;
        glm::vec4 limit(tolerance);
        if (relative)
        {
            auto lo = keys.front().Value, hi = lo;
            for (auto& k : keys)
                for (int c = 0; c < 4; ++c)
                {
                    if (k.Value[c] < lo[c])
                        lo[c] = k.Value[c];
                    if (k.Value[c] > hi[c])
                        hi[c] = k.Value[c];
                }
            limit = (hi - lo) * (tolerance * .01f);
        }
        std::vector<bool>                      keep(keys.size());
        std::vector<std::pair<size_t, size_t>> work;
        size_t                                 first = 0;
        for (size_t i = 0; i < keys.size(); ++i)
            if (keys[i].Interpolation == TimelineInterpolation::Constant || i + 1 == keys.size())
            {
                work.emplace_back(first, i);
                first = i + 1;
            }
        while (!work.empty())
        {
            auto [a, b] = work.back();
            work.pop_back();
            keep[a] = keep[b] = true;
            float  worst      = 1;
            size_t split      = a;
            for (size_t i = a + 1; i < b; ++i)
            {
                float fraction = float((keys[i].Time - keys[a].Time) / (keys[b].Time - keys[a].Time));
                auto  diff     = glm::abs(keys[i].Value - glm::mix(keys[a].Value, keys[b].Value, fraction));
                float error    = relative ? 0.f : glm::length(diff) / tolerance;
                if (relative)
                    for (int c = 0; c < 4; ++c)
                        if (limit[c] > 0 && diff[c] > error * limit[c])
                            error = diff[c] / limit[c];
                if (error > worst)
                    worst = error, split = i;
            }
            if (split != a)
            {
                work.emplace_back(a, split);
                work.emplace_back(split, b);
            }
        }
        size_t count = 0;
        for (size_t i = 0; i < keys.size(); ++i)
            if (keep[i])
                keys[count++] = keys[i];
        keys.resize(count);
    }

    void TimelineTake::Add(Scene& scene, Entity e, const TakeSource& source, bool spawned)
    {
        Stream stream;
        stream.Target      = e.GetUUID();
        stream.Binding     = Data.Bindings.size();
        std::string     id = "Actor" + std::to_string(uint64_t(stream.Target));
        TimelineBinding binding {id, e.GetComponent<TagComponent>().Tag};
        if (spawned)
        {
            SpawnedPrefabs.insert(stream.Target);
            binding.Kind           = TimelineBindingKind::Spawnable;
            binding.Prefab         = e.GetComponent<PrefabInstanceComponent>().Prefab;
            binding.Lifetime.Start = Frame / Data.FrameRate;
        }
        else
            Entities.emplace(id, stream.Target);
        Data.Bindings.push_back(binding);
        stream.Previous = e.GetComponent<TransformComponent>();
        stream.Enabled  = scene.IsEntityActive(e);
        if (source.Transform)
        {
            stream.Transform     = Data.Transforms.size();
            auto& track          = Data.Transforms.emplace_back();
            track.Binding        = id;
            track.Relative       = false;
            track.SimulationBake = e.HasComponent<RigidBodyComponent>();
            for (auto* curve : {&track.Position, &track.Rotation, &track.Scale})
                curve->Keys.reserve(size_t(60 * Data.FrameRate));
        }
        if (source.Active)
        {
            stream.Active = Data.Activations.size();
            Data.Activations.push_back({id});
            Data.Activations.back().Ranges.reserve(128);
        }
        if (e.HasComponent<SpriteAnimatorComponent>())
        {
            stream.SpriteTrack = Data.Animations.size();
            Data.Animations.push_back({id, {}, {}, true});
        }
        stream.First = Data.Properties.size();
        for (auto& path : source.Properties)
        {
            if (stream.SpriteTrack != SIZE_MAX && path == "Sprite.Sprite")
                continue;
            glm::vec4 value {};
            if (!TimelineProperty(scene, e, path, value, false))
            {
                Warning += " Cannot read " + binding.Name + "." + path;
                continue;
            }
            Data.Properties.push_back({id, path});
            Data.Properties.back().Curve.Keys.reserve(size_t(60 * Data.FrameRate));
            if (path == "Camera.Output")
                stream.PreviousOutput = e.GetComponent<CameraComponent>().Output;
            stream.Values.push_back(value);
        }
        Streams.push_back(std::move(stream));
    }

    void TimelineTake::Omit(Entity e)
    {
        ++Omitted;
        if (OmittedNames.size() < 4)
            OmittedNames.push_back(e.GetComponent<TagComponent>().Tag);
    }

    void TimelineTake::Scan(Scene& scene, UUID id, bool initial)
    {
        if (!initial && SpawnedPrefabs.count(id))
            return;
        auto e = scene.GetEntityByUUID(id);
        if (!e)
            return;
        if (!Known.count(id))
        {
            Known.insert(id);
            if (!initial)
            {
                if (e.HasComponent<PrefabInstanceComponent>() &&
                    e.GetComponent<PrefabInstanceComponent>().Prefab.IsValid())
                {
                    Add(scene, e, {id, Options.SpawnTransform, Options.SpawnActive}, true);
                    return;
                }
                Omit(e);
            }
        }
        if (e.HasComponent<RelationshipComponent>())
            for (UUID child : e.GetComponent<RelationshipComponent>().Children)
                Scan(scene, child, initial);
    }

    void TimelineTake::RememberScene(Scene& scene)
    {
        Known.clear();
        for (UUID id : scene.RootOrder())
            Scan(scene, id, true);
        EditEntities.swap(Known);
        EditScene = &scene;
    }

    void TimelineTake::Begin(Scene& scene, double fps)
    {
        Data           = {};
        Data.FrameRate = fps;
        Streams.clear();
        Entities.clear();
        Known.clear();
        Warning.clear();
        SpawnedPrefabs.clear();
        Omitted = 0;
        OmittedNames.clear();
        Frame        = 0;
        Origin       = scene.Clock.Seconds + Options.Countdown;
        PreviousTime = Elapsed = -Options.Countdown;
        if (EditScene == &scene)
            Known = EditEntities;
        else
            for (UUID id : scene.RootOrder())
                Scan(scene, id, true);
        for (auto& source : Sources)
        {
            if (!source.Enabled || (!source.Transform && !source.Active && source.Properties.empty()))
                continue;
            if (auto e = scene.GetEntityByUUID(source.Target))
            {
                bool spawned = Known.insert(source.Target).second;
                if (spawned && (!e.HasComponent<PrefabInstanceComponent>() ||
                                !e.GetComponent<PrefabInstanceComponent>().Prefab.IsValid()))
                    Omit(e);
                else
                    Add(scene, e, source, spawned);
            }
            else
                Warning += " Missing source " + std::to_string(uint64_t(source.Target));
        }
        Advance(scene);
    }

    void TimelineTake::Advance(Scene& scene) { Sample(scene, scene.Clock.Seconds - Origin); }

    void TimelineTake::Sample(Scene& scene, double elapsed)
    {
        Elapsed = elapsed;
        if (Elapsed < 0 || (Frame && Elapsed <= PreviousTime))
            return;
        uint64_t endFrame = uint64_t(std::floor(Elapsed * Data.FrameRate + 1e-6)) + 1;
        if (Options.IncludeSpawned && (Options.SpawnTransform || Options.SpawnActive) && endFrame > Frame)
            for (UUID id : scene.RootOrder())
                Scan(scene, id, false);
        for (auto& s : Streams)
        {
            if (s.Ended)
                continue;
            Entity e = scene.GetEntityByUUID(s.Target);
            if (!e)
            {
                s.Ended       = true;
                auto& binding = Data.Bindings[s.Binding];
                if (binding.Kind != TimelineBindingKind::Spawnable)
                    Warning += " Source deleted: " + binding.Name + ".";
                else
                    binding.Lifetime.End =
                        std::max(binding.Lifetime.Start + 1 / Data.FrameRate, Frame / Data.FrameRate);
                continue;
            }
            auto WarnTemporary = [&] {
                const std::string note = " Temporary pictures and animations cannot be recorded.";
                if (Warning.find(note) == std::string::npos)
                    Warning += note;
            };
            if (s.SpriteTrack != SIZE_MAX && e.HasComponent<SpriteAnimatorComponent>() && endFrame > Frame)
            {
                auto& a     = e.GetComponent<SpriteAnimatorComponent>();
                auto& clips = Data.Animations[s.SpriteTrack].Clips;
                if (a.Asset.IsRuntime())
                    WarnTemporary();
                else if (a.Player && a.Player->Clip && a.Player->Playing && a.Asset.IsValid())
                {
                    const auto& movement = *a.Player->Clip;
                    double      start    = Frame / Data.FrameRate;
                    if (clips.empty() || clips.back().End < start || clips.back().Clip != a.Asset ||
                        clips.back().Movement != movement.Name || clips.back().Speed != a.Speed)
                    {
                        auto& section    = clips.emplace_back();
                        section.Start    = start;
                        section.Clip     = a.Asset;
                        section.Movement = movement.Name;
                        section.ClipIn   = a.Player->Time();
                        section.Speed    = a.Speed;
                        section.Loop     = movement.Loop != SpriteLoop::Once;
                    }
                    clips.back().End = endFrame / Data.FrameRate;
                }
            }
            auto pose = e.GetComponent<TransformComponent>();
            // Keep the first authored angle, even if the actor turned during countdown.
            if (Frame && s.Transform != SIZE_MAX)
                pose.Rotation = RigidBake::ClosestRotation(pose.Rotation, s.Previous.Rotation);
            bool active = scene.IsEntityActive(e);
            bool jump   = Options.TeleportDistance > 0 &&
                        glm::distance(s.Previous.Position, pose.Position) > Options.TeleportDistance;
            auto blend = [&](double t) {
                return !Frame || Elapsed <= PreviousTime ?
                           1.f :
                           float(std::clamp((t - PreviousTime) / (Elapsed - PreviousTime), 0., 1.));
            };
            for (uint64_t i = Frame; i < endFrame; ++i)
            {
                double time = i / Data.FrameRate;
                float  u    = blend(time);
                if (s.Transform != SIZE_MAX)
                {
                    auto& track = Data.Transforms[s.Transform];
                    if ((s.PendingJump || (jump && u >= .99999f)) && !track.Position.Keys.empty())
                        track.Position.Keys.back().Interpolation = TimelineInterpolation::Constant;
                    s.PendingJump = false;
                    TransformComponent sample {
                        glm::mix(s.Previous.Position, pose.Position, jump && u < .99999f ? 0.f : u),
                        glm::mix(s.Previous.Rotation, pose.Rotation, u),
                        glm::mix(s.Previous.Scale, pose.Scale, u)};
                    RigidBake::AppendPose(track, time, sample);
                    track.Scale.Keys.push_back({time, glm::vec4(sample.Scale, 0)});
                }
                if (s.Active != SIZE_MAX && (u >= .99999f ? active : s.Enabled))
                {
                    auto& ranges = Data.Activations[s.Active].Ranges;
                    if (ranges.empty() || ranges.back().End < time)
                        ranges.push_back({time, (i + 1) / Data.FrameRate});
                    else
                        ranges.back().End = (i + 1) / Data.FrameRate;
                }
            }
            for (size_t j = 0; j < s.Values.size(); ++j)
            {
                auto& previous = s.Values[j];
                if (!previous)
                    continue;
                auto&     property = Data.Properties[s.First + j];
                glm::vec4 value {};
                if (!TimelineProperty(scene, e, property.Path, value, false))
                {
                    previous.reset();
                    Warning += " Lost " + property.Path;
                    continue;
                }
                for (uint64_t i = Frame; i < endFrame; ++i)
                {
                    double time = i / Data.FrameRate;
                    if (property.Path == "Camera.Output")
                    {
                        auto output =
                            blend(time) >= .99999f ? e.GetComponent<CameraComponent>().Output : s.PreviousOutput;
                        auto& keys = property.Curve.Keys;
                        if (output.IsRuntime())
                            WarnTemporary();
                        else if (keys.empty() || keys.back().Sprite != output)
                        {
                            TimelineKey key;
                            key.Time          = time;
                            key.Sprite        = output;
                            key.Interpolation = TimelineInterpolation::Constant;
                            keys.push_back(key);
                        }
                    }
                    else if (property.Path == "Sprite.Sprite")
                    {
                        auto  sprite = blend(time) >= .99999f ? e.GetComponent<SpriteRendererComponent>().Sprite :
                                                                s.PreviousSprite;
                        auto& keys   = property.Curve.Keys;
                        if (sprite.IsRuntime())
                            WarnTemporary();
                        else if (keys.empty() || keys.back().Sprite != sprite)
                        {
                            TimelineKey key;
                            key.Time          = time;
                            key.Sprite        = sprite;
                            key.Interpolation = TimelineInterpolation::Constant;
                            keys.push_back(key);
                        }
                    }
                    else if (property.IsDiscrete())
                    {
                        auto& keys = property.Curve.Keys;
                        auto  bits = blend(time) >= .99999f ? value : *previous;
                        if (keys.empty() || keys.back().Value != bits)
                        {
                            keys.push_back({time, bits});
                            keys.back().Interpolation = TimelineInterpolation::Constant;
                        }
                    }
                    else
                        property.Curve.Keys.push_back({time, glm::mix(*previous, value, blend(time))});
                }
                if (property.Path == "Sprite.Sprite")
                    s.PreviousSprite = e.GetComponent<SpriteRendererComponent>().Sprite;
                if (property.Path == "Camera.Output")
                    s.PreviousOutput = e.GetComponent<CameraComponent>().Output;
                previous = value;
            }
            if (jump && (!endFrame || (endFrame - 1) / Data.FrameRate + 1e-7 < Elapsed))
                s.PendingJump = true;
            s.Previous = pose;
            s.Enabled  = active;
        }
        Frame        = endFrame;
        PreviousTime = Elapsed;
        Data.Length  = Frame / Data.FrameRate;
    }

    void TimelineTake::Finish()
    {
        if (Omitted)
        {
            Warning += " Omitted " + std::to_string(Omitted) + " entities:";
            for (auto& name : OmittedNames)
                Warning += " " + name;
            if (Omitted > OmittedNames.size())
                Warning += " ...";
        }
        Data.Properties.erase(std::remove_if(Data.Properties.begin(),
                                             Data.Properties.end(),
                                             [](const auto& property) {
                                                 return property.Curve.Keys.empty() &&
                                                        (property.Path == "Sprite.Sprite" ||
                                                         property.Path == "Camera.Output");
                                             }),
                              Data.Properties.end());
        Data.Animations.erase(std::remove_if(Data.Animations.begin(),
                                             Data.Animations.end(),
                                             [](const auto& track) { return track.Sprites && track.Clips.empty(); }),
                              Data.Animations.end());
        for (auto& track : Data.Transforms)
        {
            Reduce(track.Position, Options.Position);
            Reduce(track.Rotation, glm::radians(Options.Degrees));
            Reduce(track.Scale, Options.Percent, true);
        }
        for (auto& property : Data.Properties)
            if (!property.IsDiscrete() && property.Path != "Sprite.Sprite" && property.Path != "Camera.Output")
                Reduce(property.Curve, Options.Percent, true);
    }

    std::filesystem::path TimelineTake::File(const std::filesystem::path& folder, std::string name, unsigned number)
    {
        for (auto& ch : name)
            if (std::strchr("/\\:*?\"<>|", ch))
                ch = '_';
        char suffix[32];
        std::snprintf(suffix, sizeof suffix, "_%03u.timeline", number);
        return folder / std::filesystem::u8path(name + suffix);
    }

    std::filesystem::path TimelineTake::Save(const std::filesystem::path& folder,
                                             std::string                  name,
                                             const TimelineData&          data,
                                             Writer                       write,
                                             unsigned                     number)
    {
        const auto out = TimelineImporter::SerializeSource(data);
        std::filesystem::create_directories(folder);
        for (unsigned i = number;; ++i)
        {
            auto path = File(folder, name, i);
#ifdef _WIN32
            auto file = _wfopen(path.c_str(), L"wbx");
#else
            auto file = std::fopen(path.c_str(), "wbx");
#endif
            if (!file)
            {
                if (errno == EEXIST)
                    continue;
                throw std::system_error(errno, std::generic_category(), path.u8string());
            }
            bool written = write(out.c_str(), 1, out.size(), file) == out.size();
            if (std::fclose(file) || !written)
            {
                std::filesystem::remove(path);
                throw std::runtime_error("Incomplete take: " + path.u8string());
            }
            return path;
        }
    }

} // namespace Kans
