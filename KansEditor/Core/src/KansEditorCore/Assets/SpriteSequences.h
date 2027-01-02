#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <map>
#include <set>
#include "Kans3D/Animation/SpriteAnimation.h"
#include "Kans3D/Asset/SourceAssetMetaData.h"
#include "EditorAssetImportService.h"

namespace Kans
{
    struct SpriteSequence
    {
        SpriteMovement           Movement;
        std::vector<std::string> Gaps;
    };
    struct FrameName
    {
        std::string Name, Number;
    };
    KANS_EDITOR_API             std::vector<SpriteSequence>
                                PlanSpritePictures(EditorAssetImportService&,
                                                   const std::filesystem::path&,
                                                   const std::set<std::filesystem::path>&,
                                                   const SpriteAnimation*,
                                                   std::vector<EditorAssetImportService::PictureBatch>&);
    FrameName                   SplitFrameName(std::string stem);
    KANS_EDITOR_API             std::vector<SpriteSequence>
                                SpriteSequences(const std::vector<SourceAssetMetadata>&                sources,
                                                const std::filesystem::path&                           folder,
                                                const std::set<std::filesystem::path>&                 files = {},
                                                const SpriteAnimation*                                 existing = nullptr,
                                                const std::function<bool(const SourceAssetMetadata&)>& prepare = {});
} // namespace Kans