#include "kspch.h"
#include "Retarget.h"
#include <glm/gtx/quaternion.hpp>
#include <yaml-cpp/yaml.h>

namespace Kans
{
    std::string SerializeRetargetProfile(const RetargetProfileData& p)
    {
        YAML::Node n;
        auto       rig = [](const RetargetRig& r) {
            YAML::Node v;
            v["Skeleton"] = r.Skeleton.ToString();
            v["Root"]     = r.Root;
            v["Pelvis"]   = r.Pelvis;
            for (auto& c : r.Chains)
            {
                YAML::Node x;
                x["Name"]  = c.Name;
                x["Start"] = c.Start;
                x["End"]   = c.End;
                v["Chains"].push_back(x);
            }
            return v;
        };
        n["Source"] = rig(p.Source);
        n["Target"] = rig(p.Target);
        for (auto& m : p.Maps)
        {
            YAML::Node x;
            x["Source"] = m.Source;
            x["Target"] = m.Target;
            x["FK"]     = int(m.Mode);
            x["IK"]     = m.IK;
            x["Blend"]  = m.Blend;
            n["Mappings"].push_back(x);
        }
        n["Joints"] = p.Joints;
        for (auto& [name, q] : p.Pose)
            for (int i = 0; i < 4; i++)
                n["Pose"][name].push_back(q[i]);
        n["HeightRatio"] = p.HeightRatio;
        for (int i = 0; i < 3; i++)
            n["Scale"].push_back(p.Scale[i]);
        return YAML::Dump(n);
    }
    std::variant<RetargetProfileData, AssetError> ParseRetargetProfile(const std::string& text)
    {
        try
        {
            auto                n = YAML::Load(text);
            RetargetProfileData p;
            auto                rig = [](YAML::Node v, RetargetRig& r) {
                r.Skeleton = AssetID::FromString(v["Skeleton"].as<std::string>());
                r.Root     = v["Root"].as<std::string>();
                r.Pelvis   = v["Pelvis"].as<std::string>();
                for (auto x : v["Chains"])
                    r.Chains.push_back(
                        {x["Name"].as<std::string>(), x["Start"].as<std::string>(), x["End"].as<std::string>()});
            };
            rig(n["Source"], p.Source);
            rig(n["Target"], p.Target);
            for (auto x : n["Mappings"])
            {
                int   mode  = x["FK"].as<int>();
                float blend = x["Blend"].as<float>();
                if (mode < 0 || mode > 2 || !(blend >= 0 && blend <= 1))
                    throw std::invalid_argument("Invalid chain settings");
                p.Maps.push_back({x["Source"].as<std::string>(),
                                  x["Target"].as<std::string>(),
                                  RetargetFK(mode),
                                  x["IK"].as<bool>(),
                                  blend});
            }
            p.Joints = n["Joints"].as<std::map<std::string, std::string>>();
            for (auto x : n["Pose"])
            {
                auto& q = p.Pose[x.first.as<std::string>()];
                for (int i = 0; i < 4; i++)
                    q[i] = x.second[i].as<float>();
                if (!(std::abs(glm::length(q) - 1) < .001f))
                    throw std::invalid_argument("Invalid pose rotation");
            }
            p.HeightRatio = n["HeightRatio"].as<float>();
            for (int i = 0; i < 3; i++)
                p.Scale[i] = n["Scale"][i].as<float>();
            if (p.HeightRatio < 0 || !std::isfinite(p.HeightRatio + glm::length(p.Scale)))
                throw std::invalid_argument("Invalid pelvis scale");
            return p;
        }
        catch (const std::exception& e)
        {
            return AssetError {AssetErrorCode::InvalidData, e.what()};
        }
    }
    namespace
    {
        std::string Key(const SkeletonJoint& j) { return j.Path.empty() ? j.Name : j.Path; }
        std::string Canonical(std::string name)
        {
            name = name.substr(name.find_last_of(":|/") + 1);
            for (auto& c : name)
                c = char(std::tolower((unsigned char)c));
            for (auto prefix : {"mixamorig", "bip001", "bip01", "armature", "rig_", "def_", "def-", "jnt_", "bone_"})
                if (name.rfind(prefix, 0) == 0)
                    name.erase(0, std::strlen(prefix));
            std::string side;
            for (auto token : {"left", "right", "_l", ".l", "-l", "_r", ".r", "-r", "l_", "r_", "l.", "r."})
            {
                auto at = name.find(token);
                if (at == std::string::npos)
                    continue;
                if (std::strlen(token) == 2 && at != 0 && at + 2 != name.size())
                    continue;
                side = std::string(token).find('l') != std::string::npos ? "l" : "r";
                name.erase(at, std::strlen(token));
                break;
            }
            name.erase(std::remove_if(name.begin(), name.end(), [](unsigned char c) { return !std::isalnum(c); }),
                       name.end());
            for (auto suffix : {"joint", "jnt", "bone", "end"})
                if (name.size() > std::strlen(suffix) &&
                    name.compare(name.size() - std::strlen(suffix), std::strlen(suffix), suffix) == 0)
                    name.resize(name.size() - std::strlen(suffix));
            return side + ":" + name;
        }
    } // namespace
    std::vector<std::string> AutoMap(RetargetProfileData& p, const SkeletonData& s, const SkeletonData& t)
    {
        std::vector<std::string> missing;
        p.Joints.clear();
        p.Maps.clear();
        for (auto& j : s.Joints)
        {
            std::string match;
            for (auto& k : t.Joints)
                if (Canonical(j.Name) == Canonical(k.Name))
                {
                    if (!match.empty())
                    {
                        match.clear();
                        break;
                    }
                    match = Key(k);
                }
            if (match.empty())
                missing.push_back(Key(j));
            else
                p.Joints[Key(j)] = match;
        }
        for (auto& x : p.Source.Chains)
            for (auto& y : p.Target.Chains)
                if (Canonical(x.Name) == Canonical(y.Name))
                {
                    p.Maps.push_back({x.Name, y.Name});
                    break;
                }
        return missing;
    }
    void MirrorOffset(RetargetProfileData& p, const SkeletonData& t, const std::string& joint)
    {
        int i = t.FindJoint(joint);
        if (i < 0 || !p.Pose.count(joint))
            return;
        auto key = Canonical(t.Joints[i].Name);
        if (key[0] == ':')
            return;
        key[0] = key[0] == 'l' ? 'r' : 'l';
        for (auto& j : t.Joints)
            if (Canonical(j.Name) == key)
            {
                auto q         = p.Pose.at(joint);
                p.Pose[Key(j)] = {q.w, q.x, -q.y, -q.z};
                break;
            }
    }
    namespace
    {
        glm::vec3 Point(const AnimationPose& pose, int j) { return glm::vec3(pose.Model[j][3]); }
        glm::quat Frame(const AnimationPose& pose, int j)
        {
            if (j < 0)
                return {1, 0, 0, 0};
            auto m = glm::mat3(pose.Model[j]);
            for (int i = 0; i < 3; i++)
                m[i] = glm::normalize(m[i]);
            return glm::normalize(glm::quat_cast(m));
        }
        struct Chain
        {
            std::vector<int>   Index;
            std::vector<float> Distance;
            float              Length = 0;
            Chain(const SkeletonData& rig, const AnimationPose& pose, const RetargetRig& r, const std::string& name)
            {
                for (auto& c : r.Chains)
                    if (c.Name == name)
                    {
                        int start = rig.FindJoint(c.Start);
                        for (int j = rig.FindJoint(c.End); j >= 0; j = rig.Joints[j].Parent)
                        {
                            Index.push_back(j);
                            if (j == start)
                                break;
                        }
                        if (Index.empty() || Index.back() != start)
                            throw std::invalid_argument("Invalid chain " + name);
                        std::reverse(Index.begin(), Index.end());
                        for (size_t i = 0; i < Index.size(); i++)
                        {
                            if (i)
                                Length += glm::distance(Point(pose, Index[i]), Point(pose, Index[i - 1]));
                            Distance.push_back(Length);
                        }
                        if (Length > 0)
                            for (auto& d : Distance)
                                d /= Length;
                        return;
                    }
                throw std::invalid_argument("Unknown chain " + name);
            }
        };
        struct Link
        {
            int   A = -1, B = -1;
            float Weight = 0;
        };
        struct Goal
        {
            Chain Target;
            int   End;
            float Ratio, Blend;
        };
        // Rotate each link toward the goal, preserving the mapped end orientation.
        void Reach(const SkeletonData& t, AnimationPose& out, const Goal& g, glm::vec3 goal)
        {
            auto& joints      = g.Target.Index;
            int   end         = joints.back();
            auto  orientation = Frame(out, end);
            if (joints.size() == 3)
            {
                // A straight chain has no CCD bend direction. Solve the triangle explicitly.
                int   base = joints[0], mid = joints[1];
                auto  origin = Point(out, base), upper = Point(out, mid) - origin,
                      lower = Point(out, end) - Point(out, mid);
                float a = glm::length(upper), b = glm::length(lower), d = glm::length(goal - origin);
                if (a > 1e-6f && b > 1e-6f && d > 1e-6f)
                {
                    auto axis = (goal - origin) / d;
                    auto bend = upper - axis * glm::dot(axis, upper);
                    if (glm::length(bend) < 1e-5f)
                        bend = glm::cross(axis, std::abs(axis.z) < .9f ? glm::vec3(0, 0, 1) : glm::vec3(1, 0, 0));
                    d           = std::clamp(d, std::max(1e-6f, std::abs(a - b)), a + b);
                    float along = (a * a - b * b + d * d) / (2 * d);
                    auto  desired =
                        axis * along + glm::normalize(bend) * std::sqrt(std::max(0.f, a * a - along * along));
                    auto aim = [&](int j, glm::vec3 from, glm::vec3 to) {
                        auto delta = glm::rotation(glm::normalize(from), glm::normalize(to));
                        out.Local[j].Rotation =
                            glm::normalize(glm::inverse(Frame(out, t.Joints[j].Parent)) * delta * Frame(out, j));
                        BuildModelPose(t, out);
                    };
                    aim(base, upper, desired);
                    aim(mid, Point(out, end) - Point(out, mid), axis * d - desired);
                }
            }
            for (int pass = 0; pass < 24 && glm::distance(Point(out, end), goal) > .0001f; pass++)
            {
                for (int i = int(joints.size()) - 2; i >= 0; --i)
                {
                    int  j = joints[i];
                    auto a = Point(out, end) - Point(out, j), b = goal - Point(out, j);
                    if (glm::length(a) < 1e-6f || glm::length(b) < 1e-6f)
                        continue;
                    auto delta = glm::rotation(glm::normalize(a), glm::normalize(b));
                    out.Local[j].Rotation =
                        glm::normalize(glm::inverse(Frame(out, t.Joints[j].Parent)) * delta * Frame(out, j));
                    BuildModelPose(t, out);
                }
            }
            out.Local[end].Rotation = glm::inverse(Frame(out, t.Joints[end].Parent)) * orientation;
            BuildModelPose(t, out);
        }
    } // namespace

    AnimationClipData BakeRetarget(const RetargetProfileData&  p,
                                   const SkeletonData&         s,
                                   const SkeletonData&         t,
                                   const AnimationClipData&    clip,
                                   const AnimationNameMapping& mapping,
                                   const ClipRetargetSettings* contacts)
    {
        auto          bound = BindAnimationClip(s, clip, mapping);
        AnimationPose sr, tr, input, out;
        RestPose(s, sr);
        RestPose(t, tr);
        for (auto& [name, q] : p.Pose)
        {
            int j = t.FindJoint(name);
            if (j >= 0)
                tr.Local[j].Rotation = tr.Local[j].Rotation * q;
        }
        BuildModelPose(s, sr);
        BuildModelPose(t, tr);
        std::vector<Link>  links(t.Joints.size());
        std::vector<Goal>  goals;
        std::map<int, int> endpoints;
        auto               pair = [&](const std::string& a, const std::string& b) {
            if (a.empty() || b.empty())
                return;
            int i = s.FindJoint(a), j = t.FindJoint(b);
            if (i >= 0 && j >= 0)
                links[j] = {i, i};
        };
        for (auto& [a, b] : p.Joints)
            pair(a, b);
        pair(p.Source.Root, p.Target.Root);
        pair(p.Source.Pelvis, p.Target.Pelvis);
        for (auto& m : p.Maps)
        {
            Chain x(s, sr, p.Source, m.Source), y(t, tr, p.Target, m.Target);
            endpoints[x.Index.back()] = y.Index.back();
            for (size_t i = 0; i < y.Index.size(); i++)
            {
                auto& link = links[y.Index[i]];
                link       = {};
                if (m.Mode == RetargetFK::None)
                    continue;
                if (m.Mode == RetargetFK::OneToOne)
                {
                    if (i < x.Index.size())
                        link = {x.Index[i], x.Index[i]};
                    continue;
                }
                float  u = y.Distance[i];
                size_t k = 0;
                while (k + 1 < x.Index.size() && x.Distance[k + 1] < u)
                    ++k;
                size_t h    = std::min(k + 1, x.Index.size() - 1);
                float  span = x.Distance[h] - x.Distance[k];
                link        = {x.Index[k], x.Index[h], span > 0 ? (u - x.Distance[k]) / span : 0};
            }
            if (m.IK && x.Length > 0 && y.Length > 0)
                goals.push_back({y, x.Index.back(), y.Length / x.Length, m.Blend});
        }
        auto optionalJoint = [](const SkeletonData& rig, const std::string& name) {
            return name.empty() ? -1 : rig.FindJoint(name);
        };
        int   pelvis = optionalJoint(s, p.Source.Pelvis), targetPelvis = optionalJoint(t, p.Target.Pelvis);
        float ratio = p.HeightRatio;
        if (ratio == 0)
        {
            ratio = 1;
            if (pelvis >= 0 && targetPelvis >= 0 && Point(sr, pelvis).y > 1e-6f && Point(tr, targetPelvis).y > 0)
                ratio = Point(tr, targetPelvis).y / Point(sr, pelvis).y;
        }
        int               root = optionalJoint(t, p.Target.Root);
        AnimationClipData result;
        result.Name        = clip.Name;
        result.SourceName  = clip.SourceName;
        result.Duration    = clip.Duration;
        result.FrameRate   = clip.FrameRate > 0 ? clip.FrameRate : 30;
        result.Events      = clip.Events;
        result.MorphTracks = clip.MorphTracks;
        for (auto& morph : result.MorphTracks)
            morph.ShapeKey = mapping.Map(morph.ShapeKey);
        if (!contacts)
            contacts = clip.Contacts.get();
        if (contacts)
        {
            auto remap = [&](const std::string& name) -> std::string {
                if (name.empty())
                    return {};
                int j = s.FindJoint(mapping.Map(name));
                if (auto found = endpoints.find(j); found != endpoints.end())
                    return Key(t.Joints[found->second]);
                if (j >= 0)
                    for (size_t i = 0; i < links.size(); i++)
                        if ((links[i].Weight < .5f ? links[i].A : links[i].B) == j)
                            return Key(t.Joints[i]);
                return {};
            };
            auto copy       = CreateRef<ClipRetargetSettings>(*contacts);
            copy->RootJoint = remap(contacts->RootJoint);
            copy->Tracks.clear();
            for (auto track : contacts->Tracks)
            {
                track.Foot = remap(track.Foot);
                track.Heel = remap(track.Heel);
                track.Toe  = remap(track.Toe);
                if (!track.Foot.empty())
                    copy->Tracks.push_back(track);
            }
            result.Contacts = copy;
        }
        for (auto& j : t.Joints)
            result.Tracks.emplace_back().Joint = Key(j);
        double count = std::ceil(result.Duration * result.FrameRate);
        if (!(count >= 0 && count <= 1000000) || (count + 1) * links.size() > 4000000)
            throw std::invalid_argument("Retarget clip too large");
        out = tr;
        for (int frame = 0; frame <= int(count); ++frame)
        {
            double time = frame == int(count) ? result.Duration : frame / result.FrameRate;
            SampleAnimation(s, bound, time, false, input);
            BuildModelPose(s, input);
            auto delta = [&](int j) { return Frame(input, j) * glm::inverse(Frame(sr, j)); };
            for (int j = 0; j < int(links.size()); ++j)
            {
                auto& local = out.Local[j];
                local       = tr.Local[j];
                int  parent = t.Joints[j].Parent;
                auto l      = links[j];
                if (l.A >= 0)
                {
                    auto rotation  = glm::slerp(delta(l.A), delta(l.B), l.Weight);
                    local.Rotation = glm::normalize(glm::inverse(Frame(out, parent)) * rotation * Frame(tr, j));
                    if (j == root || j == targetPelvis)
                    {
                        auto displacement = (Point(input, l.A) - Point(sr, l.A)) * ratio * p.Scale;
                        auto world        = glm::vec4(Point(tr, j) + displacement, 1);
                        local.Translation = glm::vec3(parent < 0 ? world : glm::inverse(out.Model[parent]) * world);
                    }
                }
                out.Model[j] = parent < 0 ? local.Matrix() : out.Model[parent] * local.Matrix();
            }
            for (auto& g : goals)
            {
                auto point = Point(input, g.End);
                Reach(t, out, g, glm::mix(point * g.Ratio, point, g.Blend));
            }
            for (size_t j = 0; j < links.size(); j++)
            {
                auto& track = result.Tracks[j];
                track.Rotation.Keys.push_back({time, out.Local[j].Rotation});
                if (int(j) == root || int(j) == targetPelvis)
                    track.Translation.Keys.push_back({time, out.Local[j].Translation});
            }
        }
        return result;
    }
} // namespace Kans
