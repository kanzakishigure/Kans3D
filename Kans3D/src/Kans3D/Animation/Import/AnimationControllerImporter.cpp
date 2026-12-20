#include "kspch.h"
#include "AnimationControllerImporter.h"
#include "Kans3D/Animation/AnimationProduct.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
namespace Kans
{
    namespace
    {
        ImportInputs ClipInputs(const AnimationControllerData& controller)
        {
            ImportInputs inputs;
            for (const auto& motion : controller.Motions)
            {
                if (motion.RetargetProfile.IsValid())
                    inputs.ProductsWithDependencies.emplace(motion.RetargetProfile, AssetType::RetargetProfile);
                if (!motion.InlineClip && motion.Clip.IsValid())
                    inputs.ProductsWithDependencies.emplace(motion.Clip, AssetType::AnimationClip);
            }
            return inputs;
        }
    } // namespace
    std::variant<ImportInputs, AssetError> AnimationControllerImporter::DiscoverInputs(const ImportContext& c) const
    {
        auto data = ReadAnimationControllerSource(c.SourceFile);
        if (auto error = std::get_if<AssetError>(&data))
            return *error;
        return ClipInputs(std::get<AnimationControllerData>(data));
    }
    std::variant<SourceInventory, AssetError> AnimationControllerImporter::Inspect(const ImportContext& c) const
    {
        auto data = ReadAnimationControllerSource(c.SourceFile);
        if (auto error = std::get_if<AssetError>(&data))
            return *error;
        return SourceInventory {};
    }
    std::variant<ImportResult, AssetError> AnimationControllerImporter::Import(const ImportContext& c) const
    {
        if (!c.SourceID.IsValid() || !c.SourceFile.is_absolute() || !c.StagingDirectory.is_absolute() ||
            !c.Settings.empty() || !c.SourceInputs.empty())
            return AssetError {AssetErrorCode::InvalidArgument, "Invalid AnimationController import context"};
        try
        {
            std::error_code ec;
            const auto      status = std::filesystem::symlink_status(c.StagingDirectory, ec);
            if (ec || !std::filesystem::is_directory(status) || std::filesystem::is_symlink(status) ||
                !std::filesystem::is_empty(c.StagingDirectory, ec) || ec)
                return AssetError {AssetErrorCode::InvalidArgument,
                                   "AnimationController staging must be empty and exclusive"};
            auto data = ReadAnimationControllerSource(c.SourceFile);
            if (auto error = std::get_if<AssetError>(&data))
                return *error;
            const auto&          controller = std::get<AnimationControllerData>(data);
            std::vector<AssetID> dependencies;
            for (const auto& input : ClipInputs(controller).ProductsWithDependencies)
            {
                const auto found = c.ProductBytes.find(input.first);
                if (found == c.ProductBytes.end())
                    return AssetError {AssetErrorCode::NotFound,
                                       "AnimationController: unknown clip " + input.first.ToString()};
                if (input.second == AssetType::RetargetProfile)
                {
                    dependencies.push_back(input.first);
                    continue;
                }
                auto clip = DecodeAnimationClipProduct(found->second.data(), found->second.size());
                if (auto error = std::get_if<AssetError>(&clip))
                    return AssetError {AssetErrorCode::InvalidData, "AnimationController Clip: " + error->Message};
                dependencies.push_back(input.first);
            }
            auto ids = AllocateLocalIDs(c.PreviousLocalIDs, {RootObjectKey});
            if (auto error = std::get_if<AssetError>(&ids))
                return *error;
            ImportResult out;
            out.LocalIDs     = std::get<LocalIDMap>(ids);
            const auto local = out.LocalIDs.at(RootObjectKey);
            auto       bytes = EncodeAnimationControllerProduct(controller);
            if (auto error = std::get_if<AssetError>(&bytes))
                return *error;
            out.Products.push_back(
                {local, AssetType::AnimationController, std::to_string(local) + ".kact", dependencies});
            auto written = WriteProductFile(c.StagingDirectory / out.Products[0].StagedFile,
                                            std::get<std::vector<std::byte>>(bytes));
            if (auto error = std::get_if<AssetError>(&written))
                return *error;
            return out;
        }
        catch (const std::exception& e)
        {
            return AssetError {AssetErrorCode::InvalidData, e.what()};
        }
    }
} // namespace Kans
