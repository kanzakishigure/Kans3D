#include "kspch.h"
#include "RetargetImporter.h"
#include "Kans3D/Animation/Retarget.h"
#include "Kans3D/Asset/Importer/Build/LocalIDMap.h"
#include "Kans3D/Asset/Loader/Loader.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"

namespace Kans
{
    namespace
    {
        ImportInputs ProfileInputs(const RetargetProfileData& profile)
        {
            ImportInputs inputs;
            for (auto id : {profile.Source.Skeleton, profile.Target.Skeleton})
                if (id.IsValid())
                    inputs.ProductsWithDependencies.emplace(id, AssetType::Skeleton);
            return inputs;
        }
    } // namespace

    std::variant<ImportInputs, AssetError> RetargetImporter::DiscoverInputs(const ImportContext& context) const
    {
        bool baked = context.SourceFile.extension() == ".animclip";
        auto read  = ReadProductFile(context.SourceFile, baked ? 256 * 1024 * 1024 : 1024 * 1024);
        if (auto* error = std::get_if<AssetError>(&read))
            return *error;
        const auto& bytes = std::get<std::vector<std::byte>>(read);
        if (baked)
            return ImportInputs {};
        auto data = ParseRetargetProfile(std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
        if (auto* error = std::get_if<AssetError>(&data))
            return *error;
        return ProfileInputs(std::get<RetargetProfileData>(data));
    }

    std::variant<ImportResult, AssetError> RetargetImporter::Import(const ImportContext& context) const
    {
        std::error_code ec;
        const auto      status = std::filesystem::symlink_status(context.StagingDirectory, ec);
        if (!context.SourceID.IsValid() || !context.SourceFile.is_absolute() ||
            !context.StagingDirectory.is_absolute() || !context.Settings.empty() || !context.SourceInputs.empty() ||
            ec || !std::filesystem::is_directory(status) || !std::filesystem::is_empty(context.StagingDirectory, ec) ||
            ec)
            return AssetError {AssetErrorCode::InvalidArgument, "Invalid retarget profile import context"};

        bool baked = context.SourceFile.extension() == ".animclip";
        auto read  = ReadProductFile(context.SourceFile, baked ? 256 * 1024 * 1024 : 1024 * 1024);
        if (auto* error = std::get_if<AssetError>(&read))
            return *error;
        const auto& bytes = std::get<std::vector<std::byte>>(read);
        if (bytes.empty())
            return AssetError {AssetErrorCode::InvalidData, "retarget profile file is empty"};
        if (baked)
        {
            auto clip = DecodeAnimationClipProduct(bytes.data(), bytes.size());
            if (auto* error = std::get_if<AssetError>(&clip))
                return *error;
            auto ids = AllocateLocalIDs(context.PreviousLocalIDs, {"clip:root"});
            if (auto* error = std::get_if<AssetError>(&ids))
                return *error;
            ImportResult result;
            result.LocalIDs = std::get<LocalIDMap>(std::move(ids));
            auto local      = result.LocalIDs.at("clip:root");
            auto file       = std::to_string(local) + ".kclip";
            auto written    = WriteProductFile(context.StagingDirectory / file, bytes);
            if (auto* error = std::get_if<AssetError>(&written))
                return *error;
            result.Products.push_back({local, AssetType::AnimationClip, file, {}});
            return result;
        }
        const auto data = ParseRetargetProfile(std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
        if (const auto* error = std::get_if<AssetError>(&data))
            return *error;
        auto ids = AllocateLocalIDs(context.PreviousLocalIDs, {RootObjectKey});
        if (auto* error = std::get_if<AssetError>(&ids))
            return *error;
        ImportResult result;
        result.LocalIDs    = std::get<LocalIDMap>(std::move(ids));
        const auto local   = result.LocalIDs.at(RootObjectKey);
        const auto file    = std::to_string(local) + ".kretarget";
        auto       written = WriteProductFile(context.StagingDirectory / file, bytes);
        if (auto* error = std::get_if<AssetError>(&written))
            return *error;
        std::vector<AssetID> dependencies;
        const auto           inputs = ProfileInputs(std::get<RetargetProfileData>(data));
        for (const auto& dependency : inputs.ProductsWithDependencies)
            dependencies.push_back(dependency.first);
        result.Products.push_back({local, AssetType::RetargetProfile, file, std::move(dependencies)});
        return result;
    }

    std::variant<Ref<RetargetProfileAsset>, AssetError>
    Loader<RetargetProfileAsset>::Load(const AssetLoadContext& context) const
    {
        if (!context.ID.IsValid() || context.Type != AssetType::RetargetProfile || !context.Data || !context.Size ||
            context.Size > 1024 * 1024)
            return AssetError {AssetErrorCode::InvalidArgument, "Invalid retarget profile product"};
        auto decoded = ParseRetargetProfile(std::string(reinterpret_cast<const char*>(context.Data), context.Size));
        if (const auto* error = std::get_if<AssetError>(&decoded))
            return *error;
        auto asset     = CreateRef<RetargetProfileAsset>(std::get<RetargetProfileData>(std::move(decoded)));
        asset->assetID = context.ID;
        return asset;
    }
} // namespace Kans
