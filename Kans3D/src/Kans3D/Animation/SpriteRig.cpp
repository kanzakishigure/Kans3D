#include "kspch.h"
#include "SpriteRig.h"
#include <map>
#include <set>
#include <glm/gtc/matrix_transform.hpp>
#include "Kans3D/Asset/Importer/Sprite/SpriteImport.h"

namespace Kans
{
    namespace
    {
        float Area(glm::vec2 a, glm::vec2 b, glm::vec2 c)
        {
            return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
        }
        bool FinitePoint(glm::vec2 v) { return std::isfinite(v.x) && std::isfinite(v.y); }

        struct Weighted
        {
            std::map<uint32_t, float> Values;
            void                      Add(const MeshSkinVertex& skin, float amount)
            {
                for (int i = 0; i < 4; ++i)
                    Values[skin.Joints[i]] += amount * skin.Weights[i];
            }
            MeshSkinVertex Result() const
            {
                MeshSkinVertex skin;
                for (auto [j, w] : Values)
                    InsertSkinInfluence(skin, j, w);
                NormalizeSkinWeights(skin);
                return skin;
            }
        };
    } // namespace
    bool ResizeSpriteCut(SpriteRegion& row, glm::uvec4 cut)
    {
        auto old = row.Rect;
        if (!cut.z || !cut.w)
            return false;
        if (!row.Rig || (old.z == cut.z && old.w == cut.w))
        {
            row.Rect = cut;
            return true;
        }
        // A UV is measured from the bottom left, cuts from the top left.
        // Clip crossing faces, reusing intersections along each shared edge.
        auto       mesh = CreateRef<SpriteRig>(*row.Rig);
        glm::dvec2 extent(cut.z, cut.w), original(old.z, old.w);
        glm::dvec2 offset(double(cut.x) - old.x, double(old.y) + old.w - cut.y - cut.w);
        mesh->Origin += mesh->Size * glm::vec2(offset / original);
        mesh->Size *= glm::vec2(extent / original);
        for (auto& p : mesh->Points)
            p.UV = glm::vec2((glm::dvec2(p.UV) * original - offset) / extent);
        for (int side = 0; side < 4; ++side)
        {
            int   axis   = side / 2;
            float limit  = float(side % 2);
            auto  inside = [&](uint32_t i) {
                float x = mesh->Points[i].UV[axis];
                return limit == 0 ? x >= 0 : x <= 1;
            };
            if (std::all_of(mesh->Indices.begin(), mesh->Indices.end(), inside))
                continue;
            std::map<std::pair<uint32_t, uint32_t>, uint32_t> cuts;
            auto                                              intersect = [&](uint32_t a, uint32_t b) {
                auto& u = mesh->Points[a];
                auto& v = mesh->Points[b];
                if (u.UV[axis] == limit)
                    return a;
                if (v.UV[axis] == limit)
                    return b;
                auto [entry, added] = cuts.emplace(std::minmax(a, b), uint32_t(mesh->Points.size()));
                if (!added)
                    return entry->second;
                float    f = (limit - u.UV[axis]) / (v.UV[axis] - u.UV[axis]);
                Weighted w;
                w.Add(u.Skin, 1 - f);
                w.Add(v.Skin, f);
                auto uv  = glm::mix(u.UV, v.UV, f);
                uv[axis] = limit;
                mesh->Points.push_back({uv, w.Result()});
                for (auto& [name, d] : mesh->Shapes)
                {
                    auto delta = [&d = d](uint32_t i) { return d.count(i) ? d.at(i) : glm::vec2(0); };
                    auto value = glm::mix(delta(a), delta(b), f);
                    if (value != glm::vec2(0))
                        d[entry->second] = value;
                }
                return entry->second;
            };
            std::vector<uint32_t> triangles;
            for (size_t t = 0; t < mesh->Indices.size(); t += 3)
            {
                uint32_t face[4], count = 0;
                for (int k = 0; k < 3; ++k)
                {
                    auto a = mesh->Indices[t + k], b = mesh->Indices[t + (k + 1) % 3];
                    if (inside(a))
                        face[count++] = a;
                    if (inside(a) != inside(b))
                        face[count++] = intersect(a, b);
                }
                for (uint32_t k = 2; k < count; ++k)
                    if (Area(mesh->Points[face[0]].UV, mesh->Points[face[k - 1]].UV, mesh->Points[face[k]].UV) > 0)
                        triangles.insert(triangles.end(), {face[0], face[k - 1], face[k]});
            }
            mesh->Indices.swap(triangles);
        }
        if (mesh->Indices.empty())
            return false;
        std::vector<uint32_t> remap(mesh->Points.size(), UINT32_MAX);
        for (auto i : mesh->Indices)
            remap[i] = 0;
        uint32_t n = 0;
        for (size_t i = 0; i < remap.size(); ++i)
            if (remap[i] != UINT32_MAX)
            {
                remap[i]          = n;
                mesh->Points[n++] = mesh->Points[i];
            }
        mesh->Points.resize(n);
        for (auto& i : mesh->Indices)
            i = remap[i];
        for (auto& item : mesh->Shapes)
        {
            std::map<uint32_t, glm::vec2> kept;
            for (auto [i, d] : item.second)
                if (remap[i] != UINT32_MAX)
                    kept[remap[i]] = d;
            item.second.swap(kept);
        }
        if (!mesh->Valid())
            return false;
        row.Rig  = std::move(mesh);
        row.Rect = cut;
        return true;
    }

    bool SpriteRig::Valid() const
    {
        if (Bones.empty() || Bones.size() > 65536 || Points.size() > UINT32_MAX || Points.empty() || Indices.empty() ||
            Indices.size() > UINT32_MAX || Indices.size() % 3 || !FinitePoint(Origin) || !FinitePoint(Origin + Size) ||
            !(Size.x > 0 && Size.y > 0))
            return false;
        std::set<std::string> names;
        for (size_t i = 0; i < Bones.size(); ++i)
        {
            const auto& b = Bones[i];
            if (b.Name.empty() || !names.insert(b.Name).second || b.Parent < -1 || b.Parent >= int(i) ||
                !FinitePoint(b.Start) || !FinitePoint(b.End) || b.Start == b.End)
                return false;
        }
        for (const auto& p : Points)
        {
            if (!FinitePoint(p.UV) || glm::clamp(p.UV, 0.f, 1.f) != p.UV)
                return false;
            double sum = 0;
            for (int k = 0; k < 4; ++k)
            {
                float w = p.Skin.Weights[k];
                if (!(w >= 0) || p.Skin.Joints[k] >= Bones.size())
                    return false;
                sum += w;
            }
            if (std::abs(sum - 1) > 1e-5)
                return false;
        }
        for (auto i : Indices)
            if (i >= Points.size())
                return false;
        for (size_t i = 0; i < Indices.size(); i += 3)
            if (!(Area(Points[Indices[i]].UV, Points[Indices[i + 1]].UV, Points[Indices[i + 2]].UV) > 0))
                return false;
        for (const auto& [name, deltas] : Shapes)
        {
            if (name.empty())
                return false;
            for (auto [index, delta] : deltas)
                if (index >= Points.size() || !FinitePoint(delta))
                    return false;
        }
        return true;
    }

    bool IsSpriteSkeleton(const SkeletonData& skeleton)
    {
        return !skeleton.Joints.empty() && skeleton.Joints.front().NodeKey.rfind("sprite/", 0) == 0;
    }
    SkeletonData SpriteRig::Skeleton() const
    {
        SkeletonData data;
        for (const auto& b : Bones)
        {
            auto& j = data.Joints.emplace_back();
            j.Name = j.Path = b.Name;
            j.NodeKey       = "sprite/" + b.Name;
            j.Parent        = b.Parent;
            auto direction  = b.End - b.Start;
            auto pose       = glm::translate(glm::mat4(1), glm::vec3(b.Start, 0)) *
                        glm::rotate(glm::mat4(1), std::atan2(direction.y, direction.x), glm::vec3(0, 0, 1));
            j.InverseBind = glm::inverse(pose);
            j.RestLocal   = j.BindLocal =
                JointTransform::FromMatrix(b.Parent < 0 ? pose : data.Joints[b.Parent].InverseBind * pose);
        }
        for (const auto& item : Shapes)
            data.ShapeKeys.push_back({item.first});
        return data;
    }
    MeshData SpriteRig::Geometry(AssetID skeleton) const
    {
        MeshData data;
        data.Skeleton     = skeleton;
        data.VertexFormat = MeshVertexFormat::Skinned;
        data.JointBounds.resize(Bones.size());
        for (uint32_t i = 0; i < Points.size(); ++i)
        {
            auto        p     = Position(i);
            const auto& point = Points[i];
            data.Vertices.push_back({{p.x, p.y, 0}, {0, 0, 1}, {point.UV.x, point.UV.y}});
            data.Skin.push_back(point.Skin);
            for (int j = 0; j < 4; ++j)
                if (point.Skin.Weights[j] > 0)
                    data.JointBounds[point.Skin.Joints[j]].Expand(glm::vec3(p, 0));
        }
        // Preserve authored winding. When a limb folds over itself, the order of
        // the bones influencing a triangle decides which face covers the other.
        std::vector<std::pair<double, size_t>> faces;
        for (size_t t = 0; t < Indices.size(); t += 3)
        {
            double rank = 0;
            for (size_t j = t; j < t + 3; ++j)
            {
                const auto& skin = Points[Indices[j]].Skin;
                for (int k = 0; k < 4; ++k)
                    rank += double(skin.Weights[k]) * Bones[skin.Joints[k]].Order;
            }
            faces.emplace_back(rank, t);
        }
        std::sort(faces.begin(), faces.end());
        for (const auto& face : faces)
            data.Indices.insert(data.Indices.end(), Indices.begin() + face.second, Indices.begin() + face.second + 3);
        for (const auto& [name, deltas] : Shapes)
        {
            if (deltas.empty())
                continue;
            auto& shape = data.MorphTargets.emplace_back();
            shape.Name  = name;
            for (auto [index, delta] : deltas)
                shape.Deltas.push_back({index, {delta.x, delta.y, 0}});
            BuildMorphBounds(shape);
        }
        BuildSingleSection(data);
        return data;
    }

    bool SpriteRig::Outline(const TextureData& picture, const SpriteRegion& region, uint32_t spacing)
    {
        auto box = region.Rect;
        if (!spacing || picture.Mips.empty() || Bones.empty() || uint64_t(box.x) + box.z > picture.Width ||
            uint64_t(box.y) + box.w > picture.Height)
            return false;
        // Only cells intersecting the alpha silhouette contribute faces. Weld shared corners,
        // retaining cavities and disconnected islands without bridging transparent space.
        std::map<std::pair<uint32_t, uint32_t>, uint32_t> corners;
        std::vector<SpritePoint>                          points;
        std::vector<uint32_t>                             triangles;
        auto                                              corner = [&](uint32_t x, uint32_t y) {
            auto [it, added] = corners.emplace(std::make_pair(x, y), uint32_t(points.size()));
            if (added)
                points.push_back({glm::vec2(x, y) / glm::vec2(box.z, box.w), {}});
            return it->second;
        };
        for (uint32_t y = 0; y < box.w;)
        {
            auto top = y + (spacing < box.w - y ? spacing : box.w - y);
            for (uint32_t x = 0; x < box.z;)
            {
                auto right  = x + (spacing < box.z - x ? spacing : box.z - x);
                bool opaque = false;
                for (uint32_t row = y; row < top && !opaque; ++row)
                    for (uint32_t col = x; col < right; ++col)
                        if (SpritePixelVisible(picture, size_t(box.y + box.w - 1 - row) * picture.Width + box.x + col))
                        {
                            opaque = true;
                            break;
                        }
                if (opaque)
                {
                    auto a = corner(x, y), b = corner(right, y), c = corner(right, top), d = corner(x, top);
                    triangles.insert(triangles.end(), {a, b, c, c, d, a});
                }
                x = right;
            }
            y = top;
        }
        if (triangles.empty())
            return false;
        Points  = std::move(points);
        Indices = std::move(triangles);
        Shapes.clear();
        AutoWeights();
        return true;
    }
    void SpriteRig::AutoWeights()
    {
        for (uint32_t i = 0; i < Points.size(); ++i)
        {
            auto& skin = Points[i].Skin;
            skin       = {};
            for (uint32_t j = 0; j < Bones.size(); ++j)
            {
                auto  d        = Bones[j].End - Bones[j].Start;
                auto  p        = Position(i) - Bones[j].Start;
                auto  v        = p - d * glm::clamp(glm::dot(d, p) / glm::dot(d, d), 0.f, 1.f);
                float distance = glm::dot(v, v) + .0001f * glm::dot(Size, Size);
                InsertSkinInfluence(skin, j, 1.f / (distance * distance));
            }
            NormalizeSkinWeights(skin);
        }
    }
    bool SpriteRig::Reparent(uint32_t joint, int parent)
    {
        if (joint >= Bones.size() || parent < -1 || parent >= int(Bones.size()))
            return false;
        if (parent < int(joint))
        {
            Bones[joint].Parent = parent;
            return true;
        }

        // Keep parents before children in the ordinary skeleton product. Move
        // the whole subtree and remap every influence, including spare lanes.
        std::vector<bool> subtree(Bones.size());
        subtree[joint] = true;
        for (size_t i = joint + 1; i < Bones.size(); ++i)
            subtree[i] = Bones[i].Parent >= 0 && subtree[Bones[i].Parent];
        if (subtree[parent])
            return false;

        Bones[joint].Parent = parent;
        std::vector<uint32_t>   remap(Bones.size());
        std::vector<SpriteBone> ordered;
        ordered.reserve(Bones.size());
        for (bool moved : {false, true})
            for (size_t i = 0; i < Bones.size(); ++i)
                if (subtree[i] == moved)
                {
                    remap[i] = uint32_t(ordered.size());
                    ordered.push_back(std::move(Bones[i]));
                }
        for (auto& bone : ordered)
            if (bone.Parent >= 0)
                bone.Parent = int(remap[bone.Parent]);
        for (auto& point : Points)
            for (auto& index : point.Skin.Joints)
                index = remap[index];
        Bones = std::move(ordered);
        return true;
    }
    bool SpriteRig::Paint(uint32_t point, uint32_t bone, float value)
    {
        if (point >= Points.size() || bone >= Bones.size() || !(value >= 0 && value <= 1))
            return false;
        auto&    skin = Points[point].Skin;
        Weighted rest;
        rest.Add(skin, 1);
        rest.Values.erase(bone);
        auto other = rest.Result();
        if (value > 0)
            other.Weights[3] = 0;
        if (!NormalizeSkinWeights(other) && value < 1)
            return false;
        skin = {};
        InsertSkinInfluence(skin, bone, value);
        for (int i = 0; i < 4; ++i)
            InsertSkinInfluence(skin, other.Joints[i], other.Weights[i] * (1 - value));
        return true;
    }
    void SpriteRig::Smooth()
    {
        std::vector<Weighted> samples(Points.size());
        for (size_t t = 0; t < Indices.size(); t += 3)
            for (size_t k = 0; k < 3; ++k)
                for (size_t j = 0; j < 3; ++j)
                    samples[Indices[t + k]].Add(Points[Indices[t + j]].Skin, k == j ? 2.f : 1.f);
        for (size_t i = 0; i < samples.size(); ++i)
            if (!samples[i].Values.empty())
                Points[i].Skin = samples[i].Result();
    }
    bool SpriteRig::Split(glm::vec2 uv)
    {
        for (size_t t = 0; t < Indices.size(); t += 3)
        {
            auto  a = Indices[t], b = Indices[t + 1], c = Indices[t + 2];
            auto  u = Points[a].UV, v = Points[b].UV, w = Points[c].UV;
            float x = Area(v, w, uv), y = Area(w, u, uv), z = Area(u, v, uv);
            if (!(x > 0 && y > 0 && z > 0))
                continue;
            Weighted weights;
            weights.Add(Points[a].Skin, x);
            weights.Add(Points[b].Skin, y);
            weights.Add(Points[c].Skin, z);
            uint32_t n = uint32_t(Points.size());
            Points.push_back({uv, weights.Result()});
            for (auto& item : Shapes)
            {
                auto& d     = item.second;
                auto  delta = [&](uint32_t index) {
                    auto found = d.find(index);
                    return found == d.end() ? glm::vec2(0) : found->second;
                };
                auto offset = (delta(a) * x + delta(b) * y + delta(c) * z) / (x + y + z);
                if (offset != glm::vec2(0))
                    d[n] = offset;
            }
            Indices[t + 2] = n;
            Indices.insert(Indices.end(), {b, c, n, c, a, n});
            return true;
        }
        return false;
    }
    bool SpriteRig::TurnEdge(uint32_t first, uint32_t second)
    {
        size_t   left = SIZE_MAX, right = SIZE_MAX;
        uint32_t a = 0, b = 0;
        for (size_t t = 0; t < Indices.size(); t += 3)
            for (size_t i = 0; i < 3; ++i)
            {
                auto u = Indices[t + i], v = Indices[t + (i + 1) % 3], w = Indices[t + (i + 2) % 3];
                if (u == first && v == second)
                {
                    left = t;
                    a    = w;
                }
                if (u == second && v == first)
                {
                    right = t;
                    b     = w;
                }
            }
        if (left == SIZE_MAX || right == SIZE_MAX || Area(Points[a].UV, Points[b].UV, Points[second].UV) <= 0 ||
            Area(Points[b].UV, Points[a].UV, Points[first].UV) <= 0)
            return false;
        Indices[left]      = a;
        Indices[left + 1]  = b;
        Indices[left + 2]  = second;
        Indices[right]     = b;
        Indices[right + 1] = a;
        Indices[right + 2] = first;
        return true;
    }
} // namespace Kans
