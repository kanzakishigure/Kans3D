#include "kspch.h"
#include "SpriteFigure.h"
#include <set>
#include "Kans3D/Animation/SpriteRig.h"
#include "Kans3D/Asset/Importer/Sprite/SpriteRigImport.h"
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/Scene/Scene.h"

namespace Kans
{
    SpriteFigure
    SpriteFigure::FromSheet(SourceAssetID source, const LocalIDMap& ids, const std::vector<SpriteRegion>& frames)
    {
        SpriteFigure figure;
        auto         skeleton = ids.find(SpriteSkeletonKey);
        if (skeleton == ids.end())
            return {};
        figure.Skeleton = {source, skeleton->second};
        std::set<std::string> categories;
        for (const auto& frame : frames)
        {
            if (!frame.Rig || frame.Removed)
                continue;
            auto& rig = *frame.Rig;
            if (figure.Bones.empty())
                for (const auto& bone : rig.Bones)
                    figure.Bones.push_back(bone.Name);
            Part part {frame.Name, {source, frame.Local}, {}, rig.Order};
            if (!rig.Category.empty())
            {
                if (!categories.insert(rig.Category).second)
                    continue;
                auto found = ids.find(SpriteCategoryKey(rig.Category));
                if (found == ids.end())
                    return {};
                part.Name    = rig.Category;
                part.Library = {source, found->second};
            }
            figure.Parts.push_back(std::move(part));
        }
        return figure;
    }
    Entity SpriteFigure::Place(Scene& scene, Entity parent, bool addParts) const
    {
        if (!Skeleton.IsValid() || Parts.empty() ||
            (addParts && (!parent || !parent.HasComponent<AnimatorComponent>())))
            return {};
        if (addParts)
        {
            auto& actor = parent.GetComponent<AnimatorComponent>();
            if (actor.Skeleton != Skeleton)
                for (const auto& name : Bones)
                    if (!actor.SkeletonSource || actor.SkeletonSource->GetData().FindJoint(name) < 0)
                    {
                        if (Log::GetCoreLogger())
                            CORE_WARN("Cannot add {}. The selected figure needs bone {}", Name, name);
                        return {};
                    }
        }
        auto root = addParts ? parent : scene.CreateEntity(Name);
        if (!addParts)
        {
            if (parent && !scene.SetParent(root, parent, {}, false))
            {
                scene.DestroyEntity(root);
                return {};
            }
            root.AddComponent<SortingGroupComponent>();
            auto& animator    = root.AddComponent<AnimatorComponent>();
            animator.Skeleton = Skeleton;
            if (!Pose.empty())
            {
                auto& controller = animator.InlineController.emplace();
                auto& clip       = controller.Motions.emplace_back().InlineClip.emplace();
                clip.Name        = "Pose";
                clip.Duration    = 1;
                for (const auto& [name, rotation] : Pose)
                {
                    auto& track         = clip.Tracks.emplace_back();
                    track.Joint         = name;
                    track.Rotation.Keys = {{0, rotation.first}, {.5, rotation.second}, {1, rotation.first}};
                }
                auto& layer = controller.Layers.emplace_back();
                layer.Name  = "Base";
                layer.States.push_back({clip.Name});
            }
        }
        std::vector<Entity> created;
        for (const auto& part : Parts)
        {
            auto child = scene.CreateEntity(part.Name);
            created.push_back(child);
            if (!scene.SetParent(child, root, {}, false))
            {
                for (auto item : created)
                    scene.DestroyEntity(item);
                if (!addParts)
                    scene.DestroyEntity(root);
                return {};
            }
            SpriteRendererComponent sprite;
            sprite.Sprite       = part.Sprite;
            sprite.SortingOrder = part.Order;
            child.AddComponent<SpriteRendererComponent>(sprite);
            if (part.Library.IsValid())
            {
                if (addParts)
                    for (auto sibling : scene.GetChildren(root))
                        if (sibling != child && sibling.HasComponent<SpriteAnimatorComponent>() &&
                            sibling.GetComponent<TagComponent>().Tag == part.Name)
                        {
                            scene.SetEntityActive(child, false);
                            break;
                        }
                SpriteAnimatorComponent variants;
                variants.Asset       = part.Library;
                variants.Manual      = true;
                variants.PlayOnStart = false;
                child.AddComponent<SpriteAnimatorComponent>(variants);
            }
        }
        return root;
    }
} // namespace Kans
