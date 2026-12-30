#pragma once
#include "Kans3D/Asset/Importer/Sprite/SpriteImport.h"
#include "Kans3D/Scene/Entity.h"

namespace Kans
{
    struct SpriteFigure
    {
        std::string Name;
        AssetID     Skeleton;
        struct Part
        {
            std::string Name;
            AssetID     Sprite, Library;
            int         Order;
        };
        std::vector<Part>                                      Parts;
        std::map<std::string, std::pair<glm::quat, glm::quat>> Pose; // local rest and preview rotations
        std::vector<std::string>                               Bones;
        static SpriteFigure FromSheet(SourceAssetID, const LocalIDMap&, const std::vector<SpriteRegion>&);
        Entity              Place(Scene&, Entity parent = {}, bool addParts = false) const;
    };
} // namespace Kans
