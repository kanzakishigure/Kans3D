#include "kspch.h"
#include "VolumeProfileImporter.h"
#include "Kans3D/Asset/Importer/Build/LocalIDMap.h"
#include "Kans3D/Asset/Loader/Loader.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Kans3D/Scene/Environment/VolumeProfile.h"

namespace Kans
{
    namespace
    {
        ImportInputs ProfileInputs(const VolumeProfileData& profile)
        {
            ImportInputs inputs;
            for (const auto& entry : profile.Overrides)
                if (auto* texture = std::get_if<AssetID>(&entry.second); texture && texture->IsValid())
                    inputs.ProductsWithDependencies.emplace(*texture, AssetType::Texture);
            return inputs;
        }
    }

    std::variant<ImportInputs, AssetError> VolumeProfileImporter::DiscoverInputs(const ImportContext& context) const
    {
        auto read = ReadProductFile(context.SourceFile, 1024 * 1024);
        if (auto* error = std::get_if<AssetError>(&read))
            return *error;
        const auto& bytes = std::get<std::vector<std::byte>>(read);
        auto data = ParseVolumeProfile(std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()), false);
        if (auto* error = std::get_if<AssetError>(&data))
            return *error;
        return ProfileInputs(std::get<VolumeProfileData>(data));
    }

    std::variant<ImportResult, AssetError> VolumeProfileImporter::Import(const ImportContext& context) const
    {
        std::error_code ec;
        const auto      status = std::filesystem::symlink_status(context.StagingDirectory, ec);
        if (!context.SourceID.IsValid() || !context.SourceFile.is_absolute() ||
            !context.StagingDirectory.is_absolute() || !context.Settings.empty() || !context.SourceInputs.empty() ||
            ec || !std::filesystem::is_directory(status) || !std::filesystem::is_empty(context.StagingDirectory, ec) ||
            ec)
            return AssetError {AssetErrorCode::InvalidArgument, "Invalid volume profile import context"};

        auto read = ReadProductFile(context.SourceFile, 1024 * 1024);
        if (auto* error = std::get_if<AssetError>(&read))
            return *error;
        const auto& bytes = std::get<std::vector<std::byte>>(read);
        if (bytes.empty())
            return AssetError {AssetErrorCode::InvalidData, "volume profile file is empty"};
        const auto data = ParseVolumeProfile(std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()), false);
        if (const auto* error = std::get_if<AssetError>(&data))
            return *error;
        auto ids = AllocateLocalIDs(context.PreviousLocalIDs, {RootObjectKey});
        if (auto* error = std::get_if<AssetError>(&ids))
            return *error;
        ImportResult result;
        result.LocalIDs    = std::get<LocalIDMap>(std::move(ids));
        const auto local   = result.LocalIDs.at(RootObjectKey);
        const auto file    = std::to_string(local) + ".kvolume";
        auto       written = WriteProductFile(context.StagingDirectory / file, bytes);
        if (auto* error = std::get_if<AssetError>(&written))
            return *error;
        std::vector<AssetID> dependencies;
        const auto inputs = ProfileInputs(std::get<VolumeProfileData>(data));
        for (const auto& dependency : inputs.ProductsWithDependencies)
            dependencies.push_back(dependency.first);
        result.Products.push_back({local, AssetType::VolumeProfile, file, std::move(dependencies)});
        return result;
    }

    std::variant<Ref<VolumeProfileAsset>, AssetError>
    Loader<VolumeProfileAsset>::Load(const AssetLoadContext& context) const
    {
        if (!context.ID.IsValid() || context.Type != AssetType::VolumeProfile || !context.Data || !context.Size ||
            context.Size > 1024 * 1024)
            return AssetError {AssetErrorCode::InvalidArgument, "Invalid volume profile product"};
        auto decoded = ParseVolumeProfile(std::string(reinterpret_cast<const char*>(context.Data), context.Size));
        if (const auto* error = std::get_if<AssetError>(&decoded))
            return *error;
        auto asset     = CreateRef<VolumeProfileAsset>(std::get<VolumeProfileData>(std::move(decoded)));
        asset->assetID = context.ID;
        return asset;
    }
} // namespace Kans
