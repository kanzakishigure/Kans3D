#include "kspch.h"
#include "SpriteAnimationImporter.h"
#include "Kans3D/Animation/SpriteAnimation.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
namespace Kans
{
    std::variant<SourceInventory, AssetError> SpriteAnimationImporter::Inspect(const ImportContext& c) const
    {
        auto inputs = DiscoverInputs(c);
        if (auto e = std::get_if<AssetError>(&inputs))
            return *e;
        return SourceInventory {};
    }
    std::variant<ImportInputs, AssetError> SpriteAnimationImporter::DiscoverInputs(const ImportContext& c) const
    {
        try
        {
            auto bytes = ReadProductFile(c.SourceFile, 64 * 1024 * 1024);
            if (auto e = std::get_if<AssetError>(&bytes))
                return *e;
            const auto& data = std::get<std::vector<std::byte>>(bytes);
            auto        library =
                SpriteAnimation::Decode(std::string(reinterpret_cast<const char*>(data.data()), data.size()));
            ImportInputs inputs;
            for (const auto& clip : library->Animations)
                for (const auto& f : clip.Frames)
                    if (f.Sprite.IsValid())
                        inputs.OptionalProducts.emplace(f.Sprite, AssetType::Sprite);
            return inputs;
        }
        catch (const std::exception& e)
        {
            return AssetError {AssetErrorCode::InvalidData, e.what()};
        }
    }
    std::variant<ImportResult, AssetError> SpriteAnimationImporter::Import(const ImportContext& c) const
    {
        try
        {
            auto bytes = ReadProductFile(c.SourceFile, 64 * 1024 * 1024);
            if (auto error = std::get_if<AssetError>(&bytes))
                return *error;
            const auto& data = std::get<std::vector<std::byte>>(bytes);
            auto        library =
                SpriteAnimation::Decode(std::string(reinterpret_cast<const char*>(data.data()), data.size()));
            auto ids = AllocateLocalIDs(c.PreviousLocalIDs, {"sprite-animation:root"});
            if (auto error = std::get_if<AssetError>(&ids))
                return *error;
            ImportResult out;
            out.LocalIDs = std::get<LocalIDMap>(ids);
            auto local   = out.LocalIDs.at("sprite-animation:root");
            out.Products.push_back({local, AssetType::SpriteAnimation, std::to_string(local) + ".ksanim", {}});
            std::set<AssetID> used;
            for (const auto& a : library->Animations)
                for (size_t i = 0; i < a.Frames.size(); ++i)
                {
                    auto id = a.Frames[i].Sprite;
                    if (!id.IsValid() || !c.ProductBytes.count(id))
                    {
                        out.Warnings.push_back(a.Name + " frame " + std::to_string(i + 1) + ": missing sprite " +
                                               id.ToString());
                        continue;
                    }
                    if (used.insert(id).second)
                        out.Products.front().Dependencies.push_back(id);
                }
            auto write = WriteProductFile(c.StagingDirectory / out.Products.front().StagedFile, data);
            if (auto error = std::get_if<AssetError>(&write))
                return *error;
            return out;
        }
        catch (const std::exception& e)
        {
            return AssetError {AssetErrorCode::InvalidData, e.what()};
        }
    }
} // namespace Kans