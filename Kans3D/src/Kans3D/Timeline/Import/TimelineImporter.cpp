#include "kspch.h"
#include "TimelineImporter.h"
#include "Kans3D/Animation/AnimationProduct.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Kans3D/Timeline/TimelineProduct.h"
namespace Kans
{
    namespace
    {
        std::variant<TimelineData, AssetError> Read(const ImportContext& c)
        {
            auto bytes = ReadProductFile(c.SourceFile, TimelineImporter::SourceBytes);
            if (auto error = std::get_if<AssetError>(&bytes))
                return *error;
            const auto& b = std::get<std::vector<std::byte>>(bytes);
            try
            {
                return DecodeTimelineNode(YAML::Load(std::string(reinterpret_cast<const char*>(b.data()), b.size())));
            }
            catch (const std::exception& e)
            {
                return AssetError {AssetErrorCode::InvalidData, e.what()};
            }
        }
    } // namespace
    std::string TimelineImporter::SerializeSource(const TimelineData& data)
    {
        if (auto valid = ValidateTimeline(data); valid.index())
            throw std::runtime_error(std::get<AssetError>(valid).Message);
        YAML::Emitter out;
        out << EncodeTimelineNode(data);
        if (!out.good())
            throw std::runtime_error(out.GetLastError());
        if (out.size() >= SourceBytes)
            throw std::runtime_error("The timeline exceeds 1 MiB. Shorten it or move tracks into a sequence.");
        return std::string(out.c_str(), out.size()) + '\n';
    }

    std::optional<AssetError> TimelineImporter::CheckTrim(const TimelineData& data, AssetID clip, double duration)
    {
        for (const auto& track : data.Animations)
            for (const auto& section : track.Clips)
                if (section.Clip == clip && (section.ClipIn >= duration || section.ClipOut > duration))
                    return AssetError {AssetErrorCode::InvalidData, "Timeline clip trim exceeds duration"};
        return {};
    }

    std::variant<ImportInputs, AssetError> TimelineImporter::DiscoverInputs(const ImportContext& c) const
    {
        auto data = Read(c);
        if (auto e = std::get_if<AssetError>(&data))
            return *e;
        return Inputs(std::get<TimelineData>(data));
    }
    ImportInputs TimelineImporter::Inputs(const TimelineData& d)
    {
        ImportInputs inputs;
        for (const auto& track : d.Properties)
            for (const auto& key : track.Curve.Keys)
                if (key.Sprite && key.Sprite->IsValid())
                    inputs.ProductsWithDependencies.emplace(
                        *key.Sprite, track.Path == "Camera.Output" ? AssetType::Texture : AssetType::Sprite);
        for (const auto& track : d.Patterns)
            for (const auto& clip : track.Clips)
                if (clip.Preset.IsValid())
                    inputs.ProductsWithDependencies.emplace(clip.Preset, AssetType::Timeline);
        for (const auto& s : d.Subsequences)
            inputs.ProductsWithDependencies.emplace(s.Child, AssetType::Timeline);
        for (const auto& b : d.Bindings)
        {
            if (b.Prefab.IsValid())
                inputs.ProductsWithDependencies.emplace(b.Prefab, AssetType::Model);
            if (b.Skeleton.IsValid())
                inputs.ProductsWithDependencies.emplace(b.Skeleton, AssetType::Skeleton);
            if (b.Particles)
                inputs.ProductsWithDependencies.emplace(b.Particles->System, AssetType::VfxSystem);
        }
        for (const auto& t : d.Animations)
            for (const auto& clip : t.Clips)
            {
                inputs.ProductsWithDependencies.emplace(
                    clip.Clip, t.Sprites ? AssetType::SpriteAnimation : AssetType::AnimationClip);
                if (clip.RetargetProfile.IsValid())
                    inputs.ProductsWithDependencies.emplace(clip.RetargetProfile, AssetType::RetargetProfile);
            }
        for (const auto& t : d.Audio)
            for (const auto& clip : t.Clips)
                inputs.ProductsWithDependencies.emplace(clip.Clip, AssetType::AudioClip);
        return inputs;
    }
    std::variant<SourceInventory, AssetError> TimelineImporter::Inspect(const ImportContext& c) const
    {
        auto data = Read(c);
        if (auto error = std::get_if<AssetError>(&data))
            return *error;
        return SourceInventory {};
    }
    std::variant<ImportResult, AssetError> TimelineImporter::Import(const ImportContext& c) const
    {
        if (!c.SourceID.IsValid() || !c.SourceFile.is_absolute() || !c.StagingDirectory.is_absolute() ||
            !c.Settings.empty() || !c.SourceInputs.empty())
            return AssetError {AssetErrorCode::InvalidArgument, "Invalid Timeline import context"};
        try
        {
            std::error_code ec;
            const auto      status = std::filesystem::symlink_status(c.StagingDirectory, ec);
            if (ec || !std::filesystem::is_directory(status) || std::filesystem::is_symlink(status) ||
                !std::filesystem::is_empty(c.StagingDirectory, ec) || ec)
                return AssetError {AssetErrorCode::InvalidArgument, "Timeline staging must be empty and exclusive"};
            auto data = Read(c);
            if (auto error = std::get_if<AssetError>(&data))
                return *error;
            auto inputs = Inputs(std::get<TimelineData>(data));
            for (const auto& [id, type] : inputs.ProductsWithDependencies)
            {
                auto found = c.ProductBytes.find(id);
                if (found == c.ProductBytes.end())
                    return AssetError {AssetErrorCode::NotFound, "Timeline dependency missing: " + id.ToString()};
                if (type == AssetType::AnimationClip)
                {
                    auto clip = DecodeAnimationClipProduct(found->second.data(), found->second.size());
                    if (auto error = std::get_if<AssetError>(&clip))
                        return *error;
                    if (auto error =
                            CheckTrim(std::get<TimelineData>(data), id, std::get<AnimationClipData>(clip).Duration))
                        return *error;
                }
            }
            auto ids = AllocateLocalIDs(c.PreviousLocalIDs, {RootObjectKey});
            if (auto error = std::get_if<AssetError>(&ids))
                return *error;
            ImportResult out;
            out.LocalIDs     = std::get<LocalIDMap>(ids);
            const auto local = out.LocalIDs.at(RootObjectKey);
            auto       valid = ValidateTimelineTree(
                std::get<TimelineData>(data), AssetID {c.SourceID, local}, [&](AssetID id) -> Ref<const TimelineAsset> {
                    auto found = c.ProductBytes.find(id);
                    if (found == c.ProductBytes.end())
                        return {};
                    auto child = DecodeTimelineProduct(found->second.data(), found->second.size());
                    if (auto value = std::get_if<TimelineData>(&child))
                        return CreateRef<TimelineAsset>(std::move(*value));
                    return {};
                });
            if (auto error = std::get_if<AssetError>(&valid))
                return *error;
            auto       bytes = EncodeTimelineProduct(std::get<TimelineData>(data));
            if (auto error = std::get_if<AssetError>(&bytes))
                return *error;
            out.Products.push_back({local, AssetType::Timeline, std::to_string(local) + ".ktln", {}});
            for (const auto& [id, type] : inputs.ProductsWithDependencies)
                out.Products[0].Dependencies.push_back(id);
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
