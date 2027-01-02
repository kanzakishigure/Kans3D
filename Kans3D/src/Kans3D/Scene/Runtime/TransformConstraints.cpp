#include "kspch.h"
#include "TransformConstraints.h"
#include <charconv>
#include <set>
#include <glm/gtx/euler_angles.hpp>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Animation/AnimatorComponent.h"
#include "Kans3D/Renderer/Shading/Deformation/Skinning.h"
#include "Kans3D/Asset/Runtime/TextureBlocks.h"
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Physics/Motion/GeometryCache.h"
#include "Kans3D/Physics/Cloth/ClothSolver.h"
#include "Kans3D/Core/Math/SurfaceSample.h"
#include <glm/gtx/intersect.hpp>

namespace Kans
{
    glm::vec3 ConstraintAxisVector(ConstraintAxis axis)
    {
        glm::vec3 result(0);
        auto      index = uint32_t(axis);
        if (index < 6)
            result[index % 3] = index < 3 ? 1.f : -1.f;
        return result;
    }
    bool operator==(const TransformConstraintSource& a, const TransformConstraintSource& b)
    {
        return a.Entity == b.Entity && a.Weight == b.Weight && a.Joint == b.Joint && a.Offset == b.Offset;
    }
    bool operator==(const AimConstraintComponent& a, const AimConstraintComponent& b)
    {
        return a.Sources == b.Sources && a.Active == b.Active && a.Weight == b.Weight && a.AimAxis == b.AimAxis &&
               a.UpAxis == b.UpAxis && a.WorldUp == b.WorldUp && a.UpObject == b.UpObject &&
               a.LimitsEnabled == b.LimitsEnabled && a.MinRotation == b.MinRotation && a.MaxRotation == b.MaxRotation &&
               a.MaxAngularSpeed == b.MaxAngularSpeed;
    }
    bool operator!=(const AimConstraintComponent& a, const AimConstraintComponent& b) { return !(a == b); }
    void AimConstraintComponent::RemapEntities(const std::function<uint64_t(uint64_t)>& remap)
    {
        if (uint64_t(UpObject))
            UpObject = UUID(remap(uint64_t(UpObject)));
        for (auto& s : Sources)
            if (uint64_t(s.Entity))
                s.Entity = UUID(remap(uint64_t(s.Entity)));
    }
    namespace
    {
        bool    Finite(glm::vec3 v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }
        int32_t JointIndex(const SkeletonData& data, const std::string& name)
        {
            auto index = data.FindJoint(name);
            if (index >= 0)
                return index;
            for (size_t j = 0; j < data.Joints.size(); ++j)
                if (data.Joints[j].NodeKey == name)
                    return int32_t(j);
            return -1;
        }
        void Validate(const AimConstraintComponent& c)
        {
            bool valid = c.Sources.size() <= 256 && std::isfinite(c.Weight) && c.Weight >= 0 && c.Weight <= 1 &&
                         uint32_t(c.AimAxis) < 6 && uint32_t(c.UpAxis) < 6 &&
                         uint32_t(c.AimAxis) % 3 != uint32_t(c.UpAxis) % 3 && Finite(c.WorldUp) &&
                         glm::length(c.WorldUp) > 1e-6f && Finite(c.MinRotation) && Finite(c.MaxRotation) &&
                         glm::all(glm::lessThanEqual(c.MinRotation, c.MaxRotation)) &&
                         std::isfinite(c.MaxAngularSpeed) && c.MaxAngularSpeed >= 0;
            for (const auto& s : c.Sources)
                valid = valid && std::isfinite(s.Weight) && s.Weight >= 0 && Finite(s.Offset) && s.Joint.size() <= 1024;
            if (!valid)
                throw std::runtime_error("Invalid AimConstraintComponent");
        }
        YAML::Node Vector(glm::vec3 v)
        {
            YAML::Node n;
            for (int i = 0; i < 3; ++i)
                n.push_back(v[i]);
            return n;
        }
        glm::vec3 Vector(const YAML::Node& n, glm::vec3 fallback)
        {
            if (!n)
                return fallback;
            if (!n.IsSequence() || n.size() != 3)
                throw std::runtime_error("Invalid constraint vector");
            return {n[0].as<float>(), n[1].as<float>(), n[2].as<float>()};
        }
    } // namespace
#include "SurfaceAnchor.inc"
    YAML::Node EncodeAimConstraint(const AimConstraintComponent& c)
    {
        Validate(c);
        YAML::Node n;
        n["Active"]          = c.Active;
        n["Weight"]          = c.Weight;
        n["AimAxis"]         = uint32_t(c.AimAxis);
        n["UpAxis"]          = uint32_t(c.UpAxis);
        n["WorldUp"]         = Vector(c.WorldUp);
        n["UpObject"]        = uint64_t(c.UpObject);
        n["LimitsEnabled"]   = c.LimitsEnabled;
        n["MinRotation"]     = Vector(c.MinRotation);
        n["MaxRotation"]     = Vector(c.MaxRotation);
        n["MaxAngularSpeed"] = c.MaxAngularSpeed;
        n["Sources"]         = YAML::Node(YAML::NodeType::Sequence);
        for (const auto& s : c.Sources)
        {
            YAML::Node item;
            item["Entity"] = uint64_t(s.Entity);
            item["Weight"] = s.Weight;
            item["Joint"]  = s.Joint;
            item["Offset"] = Vector(s.Offset);
            n["Sources"].push_back(item);
        }
        return n;
    }
    AimConstraintComponent DecodeAimConstraint(const YAML::Node& n)
    {
        if (!n.IsMap())
            throw std::runtime_error("Invalid AimConstraintComponent");
        AimConstraintComponent c;
        c.Active          = n["Active"].as<bool>(true);
        c.Weight          = n["Weight"].as<float>(1);
        c.AimAxis         = ConstraintAxis(n["AimAxis"].as<uint32_t>(5));
        c.UpAxis          = ConstraintAxis(n["UpAxis"].as<uint32_t>(1));
        c.WorldUp         = Vector(n["WorldUp"], c.WorldUp);
        c.UpObject        = UUID(n["UpObject"].as<uint64_t>(0));
        c.LimitsEnabled   = n["LimitsEnabled"].as<bool>(false);
        c.MinRotation     = Vector(n["MinRotation"], c.MinRotation);
        c.MaxRotation     = Vector(n["MaxRotation"], c.MaxRotation);
        c.MaxAngularSpeed = n["MaxAngularSpeed"].as<float>(0);
        if (auto sources = n["Sources"])
        {
            if (!sources.IsSequence() || sources.size() > 256)
                throw std::runtime_error("Invalid constraint sources");
            for (const auto& item : sources)
                c.Sources.push_back({UUID(item["Entity"].as<uint64_t>(0)),
                                     item["Weight"].as<float>(1),
                                     item["Joint"].as<std::string>(""),
                                     Vector(item["Offset"], glm::vec3(0))});
        }
        Validate(c);
        return c;
    }
    bool MultiParentConstraintComponent::operator==(const MultiParentConstraintComponent& b) const
    {
        return Active == b.Active && MaintainOffset == b.MaintainOffset && Weight == b.Weight &&
               PositionAxes == b.PositionAxes && RotationAxes == b.RotationAxes && Sources == b.Sources;
    }
    void MultiParentConstraintComponent::RemapEntities(const std::function<uint64_t(uint64_t)>& remap)
    {
        for (auto& source : Sources)
            if (uint64_t(source.Entity))
                source.Entity = UUID(remap(source.Entity));
    }
    static void Validate(const MultiParentConstraintComponent& c)
    {
        if (c.Sources.size() > 256 || !(c.Weight >= 0 && c.Weight <= 1))
            throw std::runtime_error("Invalid parent constraint");
        std::set<UUID> ids;
        for (auto& v : c.Sources)
            if (!uint64_t(v.ID) || !ids.insert(v.ID).second || !Finite(v.Offset) || !std::isfinite(v.Weight) || v.Weight < 0 || v.Joint.size() > 1024 ||
                !(std::abs(glm::length(v.Rotation) - 1) < .001f))
                throw std::runtime_error("Invalid parent source");
    }
    YAML::Node EncodeMultiParentConstraint(const MultiParentConstraintComponent& c)
    {
        Validate(c);
        YAML::Node n(YAML::NodeType::Map);
        if (!c.Active)
            n["Active"] = false;
        if (!c.MaintainOffset)
            n["MaintainOffset"] = false;
        if (c.Weight != 1)
            n["Weight"] = c.Weight;
        if (!glm::all(c.PositionAxes))
            n["PositionAxes"] = Vector(glm::vec3(c.PositionAxes));
        if (!glm::all(c.RotationAxes))
            n["RotationAxes"] = Vector(glm::vec3(c.RotationAxes));
        for (auto& v : c.Sources)
        {
            YAML::Node a;
            a["ID"] = uint64_t(v.ID);
            a["Entity"] = uint64_t(v.Entity);
            if (v.Weight != 1)
                a["Weight"] = v.Weight;
            if (!v.Joint.empty())
                a["Joint"] = v.Joint;
            if (v.Offset != glm::vec3(0))
                a["Offset"] = Vector(v.Offset);
            if (v.Rotation != glm::quat(1, 0, 0, 0))
                for (int i = 0; i < 4; i++)
                    a["Rotation"].push_back(v.Rotation[i]);
            n["Sources"].push_back(a);
        }
        return n;
    }
    MultiParentConstraintComponent DecodeMultiParentConstraint(const YAML::Node& n)
    {
        MultiParentConstraintComponent c;
        if (!n.IsMap() || (n["Sources"] && (!n["Sources"].IsSequence() || n["Sources"].size() > 256)))
            throw std::runtime_error("Invalid parent constraint");
        c.Active         = n["Active"].as<bool>(true);
        c.MaintainOffset = n["MaintainOffset"].as<bool>(true);
        c.Weight         = n["Weight"].as<float>(1);
        c.PositionAxes   = glm::bvec3(Vector(n["PositionAxes"], glm::vec3(1)));
        c.RotationAxes   = glm::bvec3(Vector(n["RotationAxes"], glm::vec3(1)));
        for (const auto& a : n["Sources"])
        {
            ParentSource v;
            v.ID = a["ID"] ? UUID(a["ID"].as<uint64_t>()) : LegacyParentSourceID(c.Sources.size());
            v.Entity = UUID(a["Entity"].as<uint64_t>());
            v.Weight = a["Weight"].as<float>(1);
            v.Joint  = a["Joint"].as<std::string>("");
            v.Offset = Vector(a["Offset"], glm::vec3(0));
            if (auto q = a["Rotation"])
                for (int i = 0; i < 4; i++)
                    v.Rotation[i] = q[i].as<float>();
            c.Sources.push_back(v);
        }
        Validate(c);
        return c;
    }
    // Transient EnTT storage keeps the terminal pass out of CA3's per-frame maps.
    // Neither the result nor its traversal state participates in snapshots.
    struct AnchorResult
    {
        enum State
        {
            Pending,
            Visiting,
            Invalid,
            Ready
        } Status = Pending;
        glm::vec3 Position {};
        glm::quat Rotation {1, 0, 0, 0};
    };

    glm::mat4 Scene::ConstraintLocalTransform(Entity e) const
    {
        const auto& t = e.GetComponent<TransformComponent>();
        if (m_ConstraintsVisible && e.HasComponent<SurfaceAnchorComponent>())
            if (auto* result = m_Registry.try_get<AnchorResult>(entt::entity(e));
                result && result->Status == AnchorResult::Ready)
                return glm::translate(glm::mat4(1), result->Position) * glm::mat4_cast(result->Rotation) *
                       glm::scale(glm::mat4(1), t.Scale);
        auto found = m_ConstraintRotations.find(e.GetUUID());
        if (!m_ConstraintsVisible || found == m_ConstraintRotations.end())
            return t.GetTransform();
        auto pos    = m_ConstraintPositions.find(e.GetUUID());
        bool parent = pos != m_ConstraintPositions.end() && e.HasComponent<MultiParentConstraintComponent>() &&
                      e.GetComponent<MultiParentConstraintComponent>().Active;
        if (!parent && (!e.HasComponent<AimConstraintComponent>() || !e.GetComponent<AimConstraintComponent>().Active))
            return t.GetTransform();
        return glm::translate(glm::mat4(1), parent ? pos->second : t.Position) * glm::mat4_cast(found->second) *
               glm::scale(glm::mat4(1), t.Scale);
    }
    static glm::quat Orientation(const glm::mat4& m) { return glm::normalize(JointTransform::FromMatrix(m).Rotation); }
    bool             Scene::SetParentOffset(Entity e, size_t index)
    {
        if (!e || !e.HasComponent<MultiParentConstraintComponent>())
            return false;
        auto& sources = e.GetComponent<MultiParentConstraintComponent>().Sources;
        if (index >= sources.size())
            return false;
        auto& v    = sources[index];
        auto  raw  = v;
        raw.Offset = glm::vec3(0);
        glm::mat4 source;
        if (!ResolveConstraintSource(raw, source) || std::abs(glm::determinant(source)) < 1e-10f)
            return false;
        auto world = GetSpringBoneRenderTransform(e);
        // Recover the input to the overall blend so applying its weight again keeps the live pose.
        const auto& c = e.GetComponent<MultiParentConstraintComponent>();
        if (c.Weight > 0 && c.Weight < 1 && m_ConstraintPositions.count(e.GetUUID()))
        {
            const auto parent = GetParent(e);
            const auto basis = parent ? GetSpringBoneRenderTransform(parent) : glm::mat4(1);
            const auto& t = e.GetComponent<TransformComponent>();
            auto local = glm::inverse(basis) * world;
            auto position = t.Position + (glm::vec3(local[3]) - t.Position) / c.Weight;
            auto rotation = glm::slerp(glm::quat(t.Rotation), Orientation(local), 1.f / c.Weight);
            world = basis * glm::translate(glm::mat4(1), position) * glm::mat4_cast(rotation);
        }
        const auto offset = glm::vec3(glm::inverse(source) * world[3]);
        const auto rotation = glm::normalize(glm::inverse(Orientation(source)) * Orientation(world));
        if (!Finite(offset) || !std::isfinite(glm::length(rotation)))
            return false;
        e.PatchComponent<MultiParentConstraintComponent>([&](auto& component) {
            component.Sources[index].Offset = offset;
            component.Sources[index].Rotation = rotation;
        });
        return true;
    }
    bool Scene::AddParentSource(Entity e, ParentSource v)
    {
        if (!e || !e.HasComponent<MultiParentConstraintComponent>())
            return false;
        auto& c = e.GetComponent<MultiParentConstraintComponent>();
        if (c.Sources.size() >= 256)
            return false;
        while (!uint64_t(v.ID) || c.FindSource(v.ID) != c.Sources.size())
            v.ID = UUID {};
        UpdateTransformConstraints();
        e.PatchComponent<MultiParentConstraintComponent>([&](auto& component) { component.Sources.push_back(v); });
        if (c.MaintainOffset && !SetParentOffset(e, c.Sources.size() - 1))
        {
            c.Sources.pop_back();
            return false;
        }
        UpdateTransformConstraints();
        return true;
    }
    bool Scene::SwitchSpace(Entity e, size_t index)
    {
        UpdateTransformConstraints();
        if (!SetParentOffset(e, index))
            return false;
        e.PatchComponent<MultiParentConstraintComponent>([&](auto& c) {
            for (size_t i = 0; i < c.Sources.size(); ++i)
                c.Sources[i].Weight = i == index ? 1.f : 0.f;
        });
        UpdateTransformConstraints();
        return true;
    }
    bool Scene::SwitchSpace(Entity e, UUID sourceID)
    {
        if (!e || !e.HasComponent<MultiParentConstraintComponent>())
            return false;
        const auto& c = e.GetComponent<MultiParentConstraintComponent>();
        const auto index = c.FindSource(sourceID);
        return index < c.Sources.size() && SwitchSpace(e, index);
    }
    bool Scene::HandleSpaceEvent(Entity owner, const AnimationEvent& event)
    {
        if (event.Name != "SwitchSpace")
            return false;
        auto p     = event.Payload.data();
        auto end   = p + event.Payload.size();
        auto split = std::find(p, end, ':');
        auto parse = [](auto first, auto last, auto& value) {
            auto result = std::from_chars(first, last, value);
            return result.ec == std::errc {} && result.ptr == last;
        };
        if (split != end)
        {
            uint64_t id;
            if (!parse(p, split, id))
                return false;
            owner = GetEntityByUUID(UUID(id));
            p     = split + 1;
        }
        // [entityUUID:]id=UUID is strict. Bare decimal values resolve by ID first,
        // then as a zero-based index for hand-written clips. index=N forces the latter.
        const std::string_view token(p, size_t(end - p));
        const bool byID = token.substr(0, 3) == "id=";
        const bool byIndex = token.substr(0, 6) == "index=";
        uint64_t value;
        if (!parse(p + (byID ? 3 : byIndex ? 6 : 0), end, value) ||
            !owner || !owner.HasComponent<MultiParentConstraintComponent>())
            return false;
        const auto& c = owner.GetComponent<MultiParentConstraintComponent>();
        if (byID || (!byIndex && c.FindSource(UUID(value)) < c.Sources.size()))
            return SwitchSpace(owner, UUID(value));
        return value < c.Sources.size() && SwitchSpace(owner, size_t(value));
    }
    bool Scene::ResolveConstraintSource(const TransformConstraintSource& source, glm::mat4& world) const
    {
        auto target = GetEntityByUUID(source.Entity);
        if (!target)
            return false;
        world = GetSpringBoneRenderTransform(target);
        if (!source.Joint.empty())
        {
            auto root = GetDeformationRoot(target);
            if (!root)
                root = target;
            Ref<const SkeletonAsset> skeleton;
            const std::vector<UUID>* joints = nullptr;
            const AnimationPose*     pose   = nullptr;
            if (root.HasComponent<AnimatorComponent>())
            {
                const auto& a = root.GetComponent<AnimatorComponent>();
                skeleton      = a.SkeletonSource;
                joints        = &a.JointEntities;
                pose          = &a.PreviewPose;
            }
            else if (root.HasComponent<ModelPoseComponent>())
            {
                const auto& a = root.GetComponent<ModelPoseComponent>();
                skeleton      = a.SkeletonSource;
                joints        = &a.JointEntities;
                pose          = &a.Pose;
            }
            if (!skeleton || !joints || !pose)
                return false;
            const auto& data  = skeleton->GetData();
            const auto  index = JointIndex(data, source.Joint);
            if (index < 0)
                return false;
            const size_t j     = size_t(index);
            auto         joint = j < joints->size() ? GetEntityByUUID((*joints)[j]) : Entity {};
            if (joint)
                world = GetSpringBoneRenderTransform(joint);
            else if (auto skin = GetSkinningPose(root); skin && j < skin->Palette.size())
                world =
                    GetSpringBoneRenderTransform(root) * skin->Palette[j] * glm::inverse(data.Joints[j].InverseBind);
            else if (j < pose->Model.size())
                world = GetSpringBoneRenderTransform(root) * pose->Model[j];
            else
                return false;
        }
        world = world * glm::translate(glm::mat4(1), source.Offset);
        return Finite(glm::vec3(world[3]));
    }
    bool Scene::GetAimConstraintTarget(Entity e, glm::vec3& target) const
    {
        if (!e || !e.HasComponent<AimConstraintComponent>())
            return false;
        double     total = 0;
        glm::dvec3 position(0);
        for (const auto& source : e.GetComponent<AimConstraintComponent>().Sources)
        {
            glm::mat4 world;
            if (std::isfinite(source.Weight) && source.Weight > 0 && ResolveConstraintSource(source, world))
            {
                position += glm::dvec3(world[3]) * double(source.Weight);
                total += source.Weight;
            }
        }
        if (total <= 0)
            return false;
        target = glm::vec3(position / total);
        return Finite(target);
    }
    void Scene::ResetTransformConstraints()
    {
        for (const auto& [id, rotation] : m_ConstraintRotations)
            if (auto e = GetEntityByUUID(id))
                DirtySubtree(e);
        for (auto h : m_Registry.view<AnchorResult>())
            DirtySubtree(Entity {h,this});
        m_Registry.clear<AnchorResult>();
        m_ConstraintRotations.clear();
        m_ConstraintPositions.clear();
        m_ResetConstraintSmoothing = true;
    }
    void Scene::UpdateTransformConstraints(double seconds)
    {
        KANS_PROFILE_SCOPE("Scene transform constraints");
        m_ConstraintsVisible = true;
        for (auto h : m_Registry.view<AnchorResult>())
            m_Registry.get<AnchorResult>(h).Status = AnchorResult::Pending;
        std::vector<UUID>    owners;
        for (auto h : m_Registry.view<AimConstraintComponent, IDComponent>())
            owners.push_back(m_Registry.get<IDComponent>(h).ID);
        for (auto h : m_Registry.view<MultiParentConstraintComponent, IDComponent>())
            owners.push_back(m_Registry.get<IDComponent>(h).ID);
        m_ConstraintPositions.clear();
        // Do not allocate a dependency traversal for scenes that do not use constraints.
        if (owners.empty() && m_ConstraintRotations.empty() && m_Registry.view<SurfaceAnchorComponent>().empty())
        {
            m_ConstraintWarnings.clear();
            m_ResetConstraintSmoothing = false;
            return;
        }
        auto& previous = m_PreviousConstraintRotations;
        previous.clear();
        previous.swap(m_ConstraintRotations);
        m_ConstraintVisits.clear();
        auto oldWarnings = std::move(m_ConstraintWarnings);
        m_ConstraintWarnings.clear();
        std::sort(owners.begin(), owners.end());
        // Parent edges matter even for unconstrained nodes: aiming at one's own child is a cycle.
        auto visit = [&](auto&& recurse, Entity e) -> bool {
            if (!e)
                return true;
            const auto id = e.GetUUID();
            const auto [state, inserted] = m_ConstraintVisits.try_emplace(id, ConstraintVisit::Visiting);
            if (!inserted)
            {
                if (state->second != ConstraintVisit::Visiting)
                    return state->second == ConstraintVisit::Valid;
                m_ConstraintWarnings.push_back("Transform constraint cycle at entity " + std::to_string(uint64_t(id)));
                return false;
            }
            bool ok = recurse(recurse, GetParent(e));
            auto dependencies = [&](const auto& c) {
                for (const auto& source : c.Sources)
                    if (source.Weight > 0)
                    {
                        ok = recurse(recurse, GetEntityByUUID(source.Entity)) && ok;
                        // A named joint may itself have an entity constraint, independently of its model root.
                        if (!source.Joint.empty())
                        {
                            Entity                   root = GetDeformationRoot(GetEntityByUUID(source.Entity));
                            Ref<const SkeletonAsset> skeleton;
                            const std::vector<UUID>* joints = nullptr;
                            if (root && root.HasComponent<AnimatorComponent>())
                            {
                                const auto& a = root.GetComponent<AnimatorComponent>();
                                skeleton      = a.SkeletonSource;
                                joints        = &a.JointEntities;
                            }
                            else if (root && root.HasComponent<ModelPoseComponent>())
                            {
                                const auto& a = root.GetComponent<ModelPoseComponent>();
                                skeleton      = a.SkeletonSource;
                                joints        = &a.JointEntities;
                            }
                            const auto index = skeleton ? JointIndex(skeleton->GetData(), source.Joint) : -1;
                            if (index >= 0 && joints && size_t(index) < joints->size())
                                ok = recurse(recurse, GetEntityByUUID((*joints)[size_t(index)])) && ok;
                        }
                    }
            };
            if (e.HasComponent<MultiParentConstraintComponent>())
            {
                const auto& c = e.GetComponent<MultiParentConstraintComponent>();
                if (c.Active && IsEntityActive(e) && c.Weight > 0)
                {
                    dependencies(c);
                    glm::vec3 position(0);
                    glm::quat sum(0, 0, 0, 0), reference(1, 0, 0, 0);
                    float     total = 0;
                    for (auto& source : c.Sources)
                    {
                        glm::mat4 world;
                        if (!ok || !(source.Weight > 0) || !ResolveConstraintSource(source, world))
                            continue;
                        auto q = Orientation(world) * source.Rotation;
                        if (total == 0)
                            reference = q;
                        if (glm::dot(reference, q) < 0)
                            q = -q;
                        sum += q * source.Weight;
                        position += glm::vec3(world[3]) * source.Weight;
                        total += source.Weight;
                    }
                    if (total > 0 && glm::length(sum) > 0)
                    {
                        auto  parent   = GetParent(e);
                        auto  basis    = parent ? GetSpringBoneRenderTransform(parent) : glm::mat4(1);
                        auto& t        = e.GetComponent<TransformComponent>();
                        auto  local    = glm::vec3(glm::inverse(basis) * glm::vec4(position / total, 1));
                        auto  rotation = glm::normalize(glm::inverse(Orientation(basis)) * sum);
                        if (!glm::all(c.RotationAxes))
                            rotation = glm::quat(glm::mix(t.Rotation, glm::eulerAngles(rotation), c.RotationAxes));
                        if (Finite(local))
                        {
                            m_ConstraintPositions[id] =
                                glm::mix(t.Position, glm::mix(t.Position, local, c.PositionAxes), c.Weight);
                            m_ConstraintRotations[id] =
                                c.Weight == 1 ? rotation :
                                                glm::normalize(glm::slerp(glm::quat(t.Rotation), rotation, c.Weight));
                        }
                    }
                }
            }
            if (e.HasComponent<AimConstraintComponent>())
            {
                const auto& c = e.GetComponent<AimConstraintComponent>();
                if (c.Active && IsEntityActive(e) && c.Weight > 0)
                {
                    dependencies(c);
                    if (uint64_t(c.UpObject))
                        ok = recurse(recurse, GetEntityByUUID(c.UpObject)) && ok;
                    if (ok)
                    {
                        glm::vec3   target;
                        const auto& t           = e.GetComponent<TransformComponent>();
                        const auto  parent      = GetParent(e);
                        const auto  parentWorld = parent ? GetSpringBoneRenderTransform(parent) : glm::mat4(1);
                        const auto  inverse     = glm::inverse(parentWorld);
                        auto        forward = ConstraintAxisVector(c.AimAxis), localUp = ConstraintAxisVector(c.UpAxis);
                        if (GetAimConstraintTarget(e, target) && glm::length(glm::cross(forward, localUp)) > 1e-6f)
                        {
                            auto direction =
                                glm::vec3(inverse * glm::vec4(target, 1)) -
                                (m_ConstraintPositions.count(id) ? m_ConstraintPositions.at(id) : t.Position);
                            auto up        = c.WorldUp;
                            if (auto object = GetEntityByUUID(c.UpObject))
                                up = glm::mat3(GetSpringBoneRenderTransform(object)) * up;
                            up = glm::mat3(inverse) * up;
                            if (Finite(direction) && Finite(up) && glm::length(direction) > 1e-6f)
                            {
                                direction = glm::normalize(direction);
                                up -= direction * glm::dot(up, direction);
                                if (glm::length(up) < 1e-6f)
                                {
                                    up = std::abs(direction.y) < .9f ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0);
                                    up -= direction * glm::dot(up, direction);
                                }
                                up = glm::normalize(up);
                                const glm::mat3 localBasis(forward, localUp, glm::cross(forward, localUp));
                                const glm::mat3 targetBasis(direction, up, glm::cross(direction, up));
                                const auto      authored = m_ConstraintRotations.count(id) ?
                                                               m_ConstraintRotations.at(id) :
                                                               glm::normalize(glm::quat(t.Rotation));
                                auto desired = glm::normalize(glm::quat_cast(targetBasis * glm::transpose(localBasis)));
                                if (c.LimitsEnabled)
                                {
                                    float pan, tilt, roll;
                                    glm::extractEulerAngleYXZ(
                                        glm::mat4_cast(glm::inverse(authored) * desired), pan, tilt, roll);
                                    auto delta = glm::clamp(
                                        glm::degrees(glm::vec3(tilt, pan, roll)), c.MinRotation, c.MaxRotation);
                                    delta   = glm::radians(delta);
                                    desired = authored * glm::quat_cast(glm::yawPitchRoll(delta.y, delta.x, delta.z));
                                }
                                desired = glm::normalize(glm::slerp(authored, desired, std::clamp(c.Weight, 0.f, 1.f)));
                                if (!m_ResetConstraintSmoothing && std::isfinite(seconds) && seconds > 0 &&
                                    std::isfinite(c.MaxAngularSpeed) && c.MaxAngularSpeed > 0)
                                {
                                    auto        last = previous.find(id);
                                    auto        from = last == previous.end() ? authored : last->second;
                                    const float angle =
                                        2.f * std::acos(std::clamp(std::abs(glm::dot(from, desired)), 0.f, 1.f));
                                    const float step = glm::radians(c.MaxAngularSpeed) * float(seconds);
                                    if (angle > step && angle > 1e-6f)
                                        desired = glm::normalize(glm::slerp(from, desired, step / angle));
                                }
                                m_ConstraintRotations[id] = desired;
                            }
                        }
                    }
                }
            }
            if (!ok)
            {
                m_ConstraintPositions.erase(id);
                m_ConstraintRotations.erase(id);
            }
            state->second = ok ? ConstraintVisit::Valid : ConstraintVisit::Invalid;
            return ok;
        };
        for (auto id : owners)
            visit(visit, GetEntityByUUID(id));
        // CA5 consumes CA3's resolved local transforms, including entity-distance inputs.
        // Start from the post-IK pose so scrubbing cannot accumulate corrective offsets.
        for (auto h : m_Registry.view<PoseDriverComponent>())
        {
            auto& drivers = m_Registry.get<PoseDriverComponent>(h);
            if (!drivers.PendingConstraints)
                continue;
            drivers.PendingConstraints = false;
            Entity root {h, this};
            auto finish = [&](auto& state, Animator* player) {
                if (!state.SkeletonSource)
                    return;
                const auto& skeleton = state.SkeletonSource->GetData();
                auto& pose = drivers.BeforeConstraints;
                if (pose.Local.size() != skeleton.Joints.size())
                    return;
                for (size_t j = 0; j < state.JointEntities.size() && j < pose.Local.size(); ++j)
                {
                    const auto id = state.JointEntities[j];
                    if (auto rotation = m_ConstraintRotations.find(id); rotation != m_ConstraintRotations.end())
                        pose.Local[j].Rotation = rotation->second;
                    if (auto position = m_ConstraintPositions.find(id); position != m_ConstraintPositions.end())
                        pose.Local[j].Translation = position->second;
                }
                BuildModelPose(skeleton, pose);
                drivers.Evaluate(skeleton, pose, player, &root, this);
                ApplyModelPose(root, skeleton, pose, state.JointEntities, state.SkinPose, state.PoseVersion, false);
            };
            if (auto* animator = m_Registry.try_get<AnimatorComponent>(h))
                finish(*animator, animator->Player.get());
            else if (auto* model = m_Registry.try_get<ModelPoseComponent>(h))
                finish(*model, nullptr);
        }
        // Terminal pass after multi-parent, aim and CA5. Blend from the CA3 result, never
        // feed an attachment back into its own corrective pose within the same frame.
        auto attach = [&](auto&& self, Entity e) -> bool {
            if (!e)
                return true;
            auto  parent = GetParent(e);
            auto* c      = m_Registry.try_get<SurfaceAnchorComponent>(entt::entity(e));
            if (!c || !IsEntityActive(e))
                return self(self, parent);
            auto& result = m_Registry.get<AnchorResult>(entt::entity(e));
            if (result.Status != AnchorResult::Pending)
                return result.Status == AnchorResult::Ready;
            result.Status       = AnchorResult::Visiting;
            auto         source = GetEntityByUUID(c->Mesh);
            SurfaceFrame frame;
            bool         valid = self(self, parent) && source && self(self, source) && EvaluateAnchor(*c, frame);
            auto         id    = e.GetUUID();
            if (valid)
            {
                auto        basis    = parent ? GetSpringBoneRenderTransform(parent) : glm::mat4(1);
                auto        local    = glm::vec3(glm::inverse(basis) * glm::vec4(frame.Position, 1));
                const auto& t        = e.GetComponent<TransformComponent>();
                auto        position = m_ConstraintPositions.count(id) ? m_ConstraintPositions.at(id) : t.Position;
                auto rotation = m_ConstraintRotations.count(id) ? m_ConstraintRotations.at(id) : glm::quat(t.Rotation);
                valid         = Finite(local);
                if (valid)
                {
                    result.Position = glm::mix(position, local, c->PositionWeight);
                    result.Rotation = glm::normalize(
                        glm::slerp(rotation, glm::inverse(Orientation(basis)) * frame.Rotation, c->RotationWeight));
                }
            }
            if (!valid)
                m_ConstraintWarnings.push_back("Invalid surface anchor or cycle on entity " +
                                               std::to_string(uint64_t(id)));
            result.Status = valid ? AnchorResult::Ready : AnchorResult::Invalid;
            return valid;
        };
        for (auto h : m_Registry.view<SurfaceAnchorComponent>())
            (void)m_Registry.get_or_emplace<AnchorResult>(h);
        for (auto h : m_Registry.view<SurfaceAnchorComponent>())
        {
            Entity owner {h, this};
            attach(attach, owner);
            DirtySubtree(owner);
        }
        // Invalidate descendants as well, including light proxies parented below a moving head.
        for (const auto& [id, rotation] : previous)
            if (auto e = GetEntityByUUID(id))
                DirtySubtree(e);
        previous.clear();
        m_ConstraintVisits.clear();
        for (const auto& [id, rotation] : m_ConstraintRotations)
            if (auto e = GetEntityByUUID(id))
                DirtySubtree(e);
        if (oldWarnings != m_ConstraintWarnings)
            for (const auto& warning : m_ConstraintWarnings)
                CORE_WARN("{}", warning);
        m_ResetConstraintSmoothing = false;
    }
} // namespace Kans
