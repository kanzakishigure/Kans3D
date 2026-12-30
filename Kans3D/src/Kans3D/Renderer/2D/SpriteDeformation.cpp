#include "kspch.h"
#include "SpriteDeformation.h"
#include <set>
#include "Kans3D/Animation/SpriteRig.h"
#include "Kans3D/Asset/Runtime/SpriteAsset.h"
#include "Kans3D/Renderer/Shading/Deformation/Skinning.h"
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Scene/Scene.h"

namespace Kans
{
    Ref<const SpriteDeformation> BindSprite(const Scene& scene, Entity entity, const SpriteAsset& asset)
    {
        auto root = scene.GetDeformationRoot(entity);
        if (!root || !root.HasComponent<AnimatorComponent>())
            return {};
        const auto& animator = root.GetComponent<AnimatorComponent>();
        const auto& data     = asset.Geometry->Source->GetGeometry();
        auto        pose     = animator.SkinPose;
        if (!pose || !animator.SkeletonSource)
        {
            if (animator.Skeleton != data.Skeleton)
                return {};
            pose.reset();
        }
        else
        {
            const auto& joints = animator.SkeletonSource->GetData().Joints;
            const auto& bones  = asset.Region.Rig->Bones;
            if (pose->Palette.size() != joints.size())
                return {};
            // A second sheet may contain only the joints that influence its clothes.
            if (joints.size() != bones.size() ||
                !std::equal(
                    bones.begin(), bones.end(), joints.begin(), [](const SpriteBone& b, const SkeletonJoint& j) {
                        return b.Name == j.Name;
                    }))
            {
                auto mapped          = CreateRef<SkinningPose>();
                mapped->Version      = pose->Version;
                mapped->ShapeKeys    = pose->ShapeKeys;
                mapped->MorphWeights = pose->MorphWeights;
                for (const auto& bone : bones)
                {
                    auto j = animator.SkeletonSource->GetData().FindJoint(bone.Name);
                    if (j < 0)
                        return {};
                    mapped->Palette.push_back(pose->Palette[j]);
                }
                pose = std::move(mapped);
            }
        }
        return CreateRef<SpriteDeformation>(SpriteDeformation {asset.Geometry, pose});
    }
    glm::mat4 SpriteRigTransform(const glm::mat4& world, bool flipX, bool flipY)
    {
        return glm::scale(world, glm::vec3(flipX ? -1 : 1, flipY ? -1 : 1, 1));
    }
    glm::vec3 SpriteDeformation::Point(uint32_t index) const
    {
        const auto& mesh = Geometry->Source->GetGeometry();
        const auto& p    = mesh.Vertices[index].Position;
        glm::vec3   value(p[0], p[1], p[2]);
        if (!Pose)
            return value;
        for (const auto& shape : mesh.MorphTargets)
        {
            auto it = std::lower_bound(shape.Deltas.begin(),
                                       shape.Deltas.end(),
                                       index,
                                       [](const MorphVertexDelta& delta, uint32_t i) { return delta.Vertex < i; });
            if (it == shape.Deltas.end() || it->Vertex != index)
                continue;
            for (size_t k = 0; k < Pose->ShapeKeys.size() && k < Pose->MorphWeights.size(); ++k)
                if (Pose->ShapeKeys[k].Name == shape.Name)
                    value += glm::vec3(it->Position[0], it->Position[1], 0) * Pose->MorphWeights[k];
        }
        return EvaluateSkinningPosition(value, mesh.Skin[index], Pose->Palette);
    }
    // Intersect alpha transitions in texture space with each triangle before mapping
    // them to the pose. A single straight row can bend at every triangle seam.
    void SpriteDeformation::Outline(const glm::mat4&                                 transform,
                                    glm::ivec2                                       extent,
                                    const std::function<bool(glm::ivec2)>&           solid,
                                    const std::function<void(glm::vec2, glm::vec2)>& emit) const
    {
        const auto&            mesh = Geometry->Source->GetGeometry();
        std::vector<glm::vec2> uv, world;
        uv.reserve(mesh.Vertices.size());
        world.reserve(mesh.Vertices.size());
        for (uint32_t i = 0; i < mesh.Vertices.size(); ++i)
        {
            const auto& t = mesh.Vertices[i].UV;
            uv.push_back(glm::vec2(t[0], t[1]) * glm::vec2(extent));
            world.emplace_back(transform * glm::vec4(Point(i), 1));
        }
        std::set<std::pair<uint32_t, uint32_t>> boundary;
        for (size_t i = 0; i < mesh.Indices.size(); i += 3)
        {
            const auto* face = mesh.Indices.data() + i;
            for (int j = 0; j < 3; ++j)
            {
                auto a = face[j], b = face[(j + 1) % 3];
                if (!boundary.erase({b, a}))
                    boundary.emplace(a, b);
            }
            for (int axis : {0, 1})
            {
                const int other = 1 - axis;
                auto      a = face[0], b = face[1], c = face[2];
                auto      sortByHeight = [&](uint32_t& x, uint32_t& y) {
                    if (uv[x][other] > uv[y][other])
                        std::swap(x, y);
                };
                sortByHeight(a, b);
                sortByHeight(b, c);
                sortByHeight(a, b);
                for (int y = int(std::ceil(std::fmax(1.f, uv[a][other]))); y < uv[c][other]; ++y)
                {
                    auto cut = [&](uint32_t u, uint32_t v) {
                        float t = (y - uv[u][other]) / (uv[v][other] - uv[u][other]);
                        return std::pair {glm::mix(uv[u][axis], uv[v][axis], t), glm::mix(world[u], world[v], t)};
                    };
                    auto left = cut(a, c), right = y < uv[b][other] ? cut(a, b) : cut(b, c);
                    if (left.first > right.first)
                        std::swap(left, right);
                    // Roundoff in an interpolated endpoint must not address the next atlas cut.
                    right.first = std::fmin(right.first, float(extent[axis]));
                    if (left.first >= right.first)
                        continue;
                    auto point = [&](float x) {
                        return glm::mix(left.second, right.second, (x - left.first) / (right.first - left.first));
                    };
                    float start = -1;
                    for (int x = int(left.first); x < right.first; ++x)
                    {
                        auto pixel = [&](int row) { return axis ? glm::ivec2(row, x) : glm::ivec2(x, row); };
                        bool edge  = solid(pixel(y)) != solid(pixel(y - 1));
                        if (edge && start < 0)
                            start = std::fmax(float(x), left.first);
                        if (!edge && start >= 0)
                        {
                            emit(point(start), point(float(x)));
                            start = -1;
                        }
                    }
                    if (start >= 0)
                        emit(point(start), right.second);
                }
            }
        }
        // Open mesh edges also cast, but only along the opaque portion of each edge.
        std::vector<float> cuts;
        for (const auto& [a, b] : boundary)
        {
            cuts = {0, 1};
            for (int axis : {0, 1})
            {
                float x = uv[a][axis], y = uv[b][axis];
                for (int p = int(std::fmin(x, y)) + 1; p < std::fmax(x, y); ++p)
                    cuts.push_back((p - x) / (y - x));
            }
            std::sort(cuts.begin(), cuts.end());
            float start = -1;
            for (size_t i = 1; i < cuts.size(); ++i)
            {
                if (cuts[i] == cuts[i - 1])
                    continue;
                auto p = glm::mix(uv[a], uv[b], (cuts[i] + cuts[i - 1]) * .5f);
                // Faces wind counterclockwise. Sample the inside at exact pixel borders.
                auto d    = uv[b] - uv[a];
                auto cell = glm::ivec2(glm::floor(p));
                if (d.x == 0 && d.y > 0 && p.x == cell.x)
                    --cell.x;
                if (d.y == 0 && d.x < 0 && p.y == cell.y)
                    --cell.y;
                bool visible = solid(glm::clamp(cell, glm::ivec2(0), extent - 1));
                if (visible && start < 0)
                    start = cuts[i - 1];
                if (!visible && start >= 0)
                {
                    emit(glm::mix(world[a], world[b], start), glm::mix(world[a], world[b], cuts[i - 1]));
                    start = -1;
                }
            }
            if (start >= 0)
                emit(glm::mix(world[a], world[b], start), world[b]);
        }
    }
    Bounds SpriteDeformation::WorldBounds(const glm::mat4& transform) const
    {
        Bounds result;
        for (uint32_t i = 0; i < Geometry->Source->GetGeometry().Vertices.size(); ++i)
            result.Expand(glm::vec3(transform * glm::vec4(Point(i), 1)));
        return result;
    }
    Bounds SpriteDeformation::ConservativeBounds() const
    {
        return DeformedBounds(Geometry->Source->GetGeometry(), Pose.get());
    }
} // namespace Kans
