#include "kspch.h"
#include "Kans3D/Renderer/View/RenderView.h"
#include "Kans3D/Renderer/Shading/Deformation/Skinning.h"
#include "SpriteDeformation.h"

namespace Kans
{
    namespace
    {
        using Parts    = std::vector<ViewSprite*>;
        using Sequence = std::vector<uint64_t>;

        Ref<const RuntimeMesh> Combine(const Parts& parts)
        {
            MeshData    mesh;
            const auto& first = parts.front()->Deformation->Geometry->Source->GetGeometry();
            mesh.VertexFormat = MeshVertexFormat::Skinned;
            mesh.Skeleton     = first.Skeleton;
            mesh.JointBounds.resize(first.JointBounds.size());
            for (auto sprite : parts)
            {
                const auto& part = sprite->Deformation->Geometry->Source->GetGeometry();
                if (part.JointBounds.size() != mesh.JointBounds.size() ||
                    part.Vertices.size() + mesh.Vertices.size() > UINT32_MAX ||
                    part.Indices.size() + mesh.Indices.size() > UINT32_MAX)
                    return {};
                auto offset = uint32_t(mesh.Vertices.size());
                auto uv     = sprite->UVRect;
                for (auto vertex : part.Vertices)
                {
                    auto tex  = glm::mix(glm::vec2(uv), glm::vec2(uv.z, uv.w), glm::vec2(vertex.UV[0], vertex.UV[1]));
                    vertex.UV = {tex.x, tex.y};
                    mesh.Vertices.push_back(vertex);
                }
                for (auto index : part.Indices)
                    mesh.Indices.push_back(offset + index);
                mesh.Skin.insert(mesh.Skin.end(), part.Skin.begin(), part.Skin.end());
                for (size_t j = 0; j < part.JointBounds.size(); ++j)
                    mesh.JointBounds[j].Expand(part.JointBounds[j]);
            }
            BuildSingleSection(mesh);
            return CreateRef<RuntimeMesh>(std::move(mesh));
        }
    } // namespace

    void BatchSpriteFigures(RenderView& view)
    {
        // Only collapse a complete sorting group with identical surface state.
        // Picks, selection and mixed groups retain individual entity ownership.
        if (view.Sorting.Paths.empty() || !view.Highlights.Selected.empty() || !view.Highlights.Highlights.empty() ||
            !view.Highlights.Isolate.empty() || view.DebugMode != SceneViewMode::Lit || view.SortingColours ||
            view.LayerColours || view.ImmediateOrder.size() > 1 ||
            (!view.ImmediateOrder.empty() &&
             (view.ImmediateOrder.front().Kind != ViewImmediateKind::Sprites || view.ImmediateOrder.front().Index ||
              (view.ImmediateOrder.front().Count != SIZE_MAX &&
               view.ImmediateOrder.front().Count != view.Sprites.size()))))
            return;
        struct Group
        {
            size_t Members = 0;
            Parts  Pieces;
            bool   Mixed = false;
        };
        std::unordered_map<uint64_t, Group> groups;
        for (const auto& [id, object] : view.Sorting.Objects)
            if (object.Group)
            {
                auto& group = groups[object.Group];
                if (id != object.Group)
                    ++group.Members;
                if (view.Sorting.Components.find(id) != view.Sorting.Components.end())
                    group.Mixed = true;
            }
        for (const auto& entry : view.Sorting.Paths)
        {
            const auto& path = entry.second;
            if (path.size() > 1)
                groups[path[path.size() - 2].ID].Mixed = true;
        }
        auto exclude = [&](uint64_t id) {
            if (auto it = groups.find(id); it != groups.end())
                it->second.Mixed = true;
        };
        for (const auto& draw : view.Draws)
            exclude(draw.EntityID);
        for (const auto& text : view.Texts)
            exclude(text.EntityID);
        for (const auto& panel : view.UIs)
            exclude(panel.EntityID);
        for (auto& sprite : view.Sprites)
        {
            if (!sprite.EntityID && sprite.Deformation)
                return;
            auto& item = view.Sorting.Get({sprite.EntityID, sprite.Part});
            if (!item.Group)
                continue;
            auto& group = groups[item.Group];
            if (group.Mixed)
                continue;
            if (sprite.EntityID == item.Group || !sprite.Deformation || !sprite.Deformation->Pose ||
                sprite.Lighting != SpriteLighting::Material || sprite.Material.IsValid() || sprite.Parameters ||
                sprite.RenderCustomDepth || sprite.Pending || item.Centre || item.Interaction ||
                !(sprite.Facing == SpriteFacing {}) ||
                !sprite.Deformation->Geometry->Source->GetGeometry().MorphTargets.empty())
            {
                group.Mixed = true;
                continue;
            }
            if (!group.Pieces.empty())
            {
                auto first = group.Pieces.front();
                if (first->Deformation->Pose != sprite.Deformation->Pose || first->Transform != sprite.Transform ||
                    first->Color != sprite.Color || first->TextureAsset != sprite.TextureAsset ||
                    first->PixelSnap != sprite.PixelSnap || first->InstanceRoot != sprite.InstanceRoot)
                {
                    group.Mixed = true;
                    continue;
                }
            }
            group.Pieces.push_back(&sprite);
        }

        // Runtime mesh identities never repeat. Retain only sequences seen in
        // the current view so swapping art or changing order retires old uploads.
        using Cache = std::map<Sequence, Ref<const RuntimeMesh>>;
        static thread_local Cache previous;
        Cache                     current;
        for (auto& entry : groups)
        {
            auto& group = entry.second;
            auto& parts = group.Pieces;
            if (group.Mixed || parts.size() != group.Members || parts.size() < 2)
                continue;
            std::sort(parts.begin(), parts.end(), [&](const ViewSprite* a, const ViewSprite* b) {
                return view.Sorting.Before({a->EntityID, a->Part}, 0, {b->EntityID, b->Part}, 0);
            });
            Sequence key;
            for (auto part : parts)
                key.push_back(part->Deformation->Geometry->Identity);
            auto& mesh = current[key];
            if (!mesh)
            {
                auto it = previous.find(key);
                mesh    = it == previous.end() ? Combine(parts) : it->second;
            }
            if (!mesh)
                continue;
            auto& first       = *parts[0];
            first.Deformation = CreateRef<SpriteDeformation>(SpriteDeformation {mesh, first.Deformation->Pose});
            first.UVRect      = {0, 0, 1, 1};
            for (size_t i = 1; i < parts.size(); ++i)
                parts[i]->EntityID = 0;
        }
        previous.swap(current);
        auto& sprites = view.Sprites;
        sprites.erase(std::remove_if(sprites.begin(),
                                     sprites.end(),
                                     [](const ViewSprite& s) { return s.Deformation && !s.EntityID; }),
                      sprites.end());
        if (!view.ImmediateOrder.empty() && view.ImmediateOrder.front().Count != SIZE_MAX)
            view.ImmediateOrder.front().Count = sprites.size();
    }
} // namespace Kans
