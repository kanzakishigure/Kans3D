#include "kspch.h"
#include "ClothImporter.h"
#include <fstream>
#include <charconv>
#include "Kans3D/Asset/Product/MeshProduct.h"
#include "Kans3D/Animation/AnimationProduct.h"
#include "Kans3D/Asset/Loader/Loader.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Kans3D/Physics/Cloth/ClothAsset.h"
#include "Kans3D/Physics/Motion/GeometryCache.h"
namespace Kans
{
    namespace
    {
        std::variant<ClothData, AssetError> Read(const ImportContext& c)
        {
            auto bytes = ReadProductFile(c.SourceFile, 128 * 1024 * 1024);
            if (auto error = std::get_if<AssetError>(&bytes))
                return *error;
            const auto& b = std::get<std::vector<std::byte>>(bytes);
            try
            {
                return DecodeClothNode(YAML::Load(std::string(reinterpret_cast<const char*>(b.data()), b.size())));
            }
            catch (const std::exception& e)
            {
                return AssetError {AssetErrorCode::InvalidData, e.what()};
            }
        }
    } // namespace
    std::variant<ImportInputs, AssetError> ClothImporter::DiscoverInputs(const ImportContext& c) const
    {
        auto data = Read(c);
        if (auto e = std::get_if<AssetError>(&data))
            return *e;
        ImportInputs inputs;
        const auto   id = std::get<ClothData>(data).Mesh;
        if (id.IsValid())
            inputs.Products.push_back(id);
        return inputs;
    }
    std::variant<SourceInventory, AssetError> ClothImporter::Inspect(const ImportContext& c) const
    {
        auto data = Read(c);
        if (auto error = std::get_if<AssetError>(&data))
            return *error;
        return SourceInventory {};
    }
    std::variant<ImportResult, AssetError> ClothImporter::Import(const ImportContext& c) const
    {
        if (!c.SourceID.IsValid() || !c.SourceFile.is_absolute() || !c.StagingDirectory.is_absolute() ||
            !c.Settings.empty() || !c.SourceInputs.empty())
            return AssetError {AssetErrorCode::InvalidArgument, "Invalid Cloth import context"};
        try
        {
            std::error_code ec;
            const auto      status = std::filesystem::symlink_status(c.StagingDirectory, ec);
            if (ec || !std::filesystem::is_directory(status) || std::filesystem::is_symlink(status) ||
                !std::filesystem::is_empty(c.StagingDirectory, ec) || ec)
                return AssetError {AssetErrorCode::InvalidArgument, "Cloth staging must be empty and exclusive"};
            auto data = Read(c);
            if (auto error = std::get_if<AssetError>(&data))
                return *error;
            if (!std::get<ClothData>(data).Mesh.IsValid())
                return AssetError {AssetErrorCode::InvalidData, "Cloth source mesh ID must be valid"};
            auto ids = AllocateLocalIDs(c.PreviousLocalIDs, {RootObjectKey});
            if (auto error = std::get_if<AssetError>(&ids))
                return *error;
            ImportResult out;
            out.LocalIDs                       = std::get<LocalIDMap>(ids);
            const auto                   local = out.LocalIDs.at(RootObjectKey);
            const auto                   text  = YAML::Dump(EncodeClothNode(std::get<ClothData>(data)));
            const std::vector<std::byte> bytes(reinterpret_cast<const std::byte*>(text.data()),
                                               reinterpret_cast<const std::byte*>(text.data() + text.size()));
            out.Products.push_back(
                {local, AssetType::Cloth, std::to_string(local) + ".kcloth", {std::get<ClothData>(data).Mesh}});
            auto written = WriteProductFile(c.StagingDirectory / out.Products[0].StagedFile, bytes);
            if (auto error = std::get_if<AssetError>(&written))
                return *error;
            return out;
        }
        catch (const std::exception& e)
        {
            return AssetError {AssetErrorCode::InvalidData, e.what()};
        }
    }

    ImportSettingsSchema PointCacheImporter::GetSettingsSchema() const
    {
        using Kind = ImportSettingDesc::Type;
        ImportSettingsSchema schema;
        auto                 add = [&](const char* key, Kind type, const char* value, const char* label) {
            ImportSettingDesc d;
            d.Key     = key;
            d.Kind    = type;
            d.Default = value;
            d.Label   = label;
            d.Group   = "Point cache";
            if (type == Kind::Asset)
                d.AssetKind = AssetType::StaticMesh;
            if (type == Kind::Int)
            {
                d.Min = 0;
                d.Max = 1000000;
            }
            schema.Settings.push_back(d);
        };
        add("pc2.mesh", Kind::Asset, "", "Companion mesh");
        add("pc2.scale", Kind::Float, "1", "Scale");
        add("pc2.fps", Kind::Float, "30", "Source FPS");
        add("pc2.zUp", Kind::Bool, "true", "Z up to Y up");
        add("pc2.all", Kind::Bool, "true", "All frames");
        add("pc2.first", Kind::Int, "0", "First");
        add("pc2.last", Kind::Int, "0", "Last");
        add("pc2.quantize", Kind::Bool, "true", "Quantize to 16 bits");
        return schema;
    }
    namespace
    {
        PointCacheOptions ParsePC2(const std::map<std::string, std::string>& settings)
        {
            PointCacheOptions o;
            bool              all = true;
            for (auto& [key, value] : settings)
            {
                auto number = [&key = key, &value = value](auto& dst) {
                    auto end    = value.data() + value.size();
                    auto result = std::from_chars(value.data(), end, dst);
                    if (result.ec != std::errc() || result.ptr != end || !std::isfinite(double(dst)))
                        throw std::runtime_error("Invalid " + key);
                };
                auto flag = [&key = key, &value = value]() {
                    if (value != "true" && value != "false")
                        throw std::runtime_error("Invalid " + key);
                    return value == "true";
                };
                if (key == "pc2.scale")
                    number(o.Scale);
                else if (key == "pc2.fps")
                    number(o.FPS);
                else if (key == "pc2.first")
                    number(o.First);
                else if (key == "pc2.last")
                    number(o.Last);
                else if (key == "pc2.zUp")
                    o.ZUp = flag();
                else if (key == "pc2.quantize")
                    o.Quantize = flag();
                else if (key == "pc2.all")
                    all = flag();
                else if (key != "pc2.mesh")
                    throw std::runtime_error("Unknown PC2 setting");
            }
            if (all)
            {
                o.First = 0;
                o.Last  = -1;
            }
            else if (!settings.count("pc2.last"))
                o.Last = 0;
            if (o.First < 0 || (!all && o.Last < o.First) || o.FPS <= 0 || o.Scale == 0)
                throw std::runtime_error("Invalid PC2 range, FPS or scale");
            return o;
        }
    } // namespace
    std::variant<std::monostate, AssetError>
    PointCacheImporter::ValidateSettings(const std::map<std::string, std::string>& settings) const
    {
        try
        {
            ParsePC2(settings);
            return std::monostate {};
        }
        catch (const std::exception& e)
        {
            return AssetError {AssetErrorCode::InvalidArgument, e.what()};
        }
    }
    std::variant<ImportInputs, AssetError> PointCacheImporter::DiscoverInputs(const ImportContext& c) const
    {
        auto it = c.Settings.find("pc2.mesh");
        auto id = it == c.Settings.end() ? AssetID {} : AssetID::FromString(it->second);
        if (!id.IsValid())
            return AssetError {AssetErrorCode::InvalidArgument, "Choose a companion mesh in PC2 import settings"};
        ImportInputs inputs;
        inputs.ProductsWithDependencies[id] = AssetType::StaticMesh;
        return inputs;
    }
    std::variant<ImportResult, AssetError> PointCacheImporter::Import(const ImportContext& c) const
    {
        auto inputs = DiscoverInputs(c);
        if (auto err = std::get_if<AssetError>(&inputs))
            return *err;
        try
        {
            const auto mesh = std::get<ImportInputs>(inputs).ProductsWithDependencies.begin()->first;
            auto       data = &c.ProductBytes.at(mesh);
            if (IsMeshProductAlias(data->data(), data->size()))
            {
                auto alias = DecodeMeshProductAlias(data->data(), data->size());
                if (auto err = std::get_if<AssetError>(&alias))
                    return *err;
                data = &c.ProductBytes.at(std::get<MeshProductAlias>(alias).Geometry);
            }
            auto decoded = DecodeMeshProduct(data->data(), data->size());
            if (auto err = std::get_if<AssetError>(&decoded))
                return *err;
            std::ifstream file(c.SourceFile, std::ios::binary);
            auto          cache = GeometryCache::Import(file, std::get<MeshData>(decoded), ParsePC2(c.Settings));
            auto          ids   = AllocateLocalIDs(c.PreviousLocalIDs, {"geometry:root"});
            if (auto err = std::get_if<AssetError>(&ids))
                return *err;
            ImportResult result;
            result.LocalIDs = std::get<LocalIDMap>(ids);
            auto local      = result.LocalIDs.at("geometry:root");
            result.Products.push_back({local, AssetType::GeometryCache, std::to_string(local) + ".kcache", {mesh}});
            auto written = WriteProductFile(c.StagingDirectory / result.Products.front().StagedFile, cache->Encode());
            if (auto err = std::get_if<AssetError>(&written))
                return *err;
            return result;
        }
        catch (const std::exception& e)
        {
            return AssetError {AssetErrorCode::InvalidData, e.what()};
        }
    }

    std::variant<Ref<GeometryCache>, AssetError> Loader<GeometryCache>::Load(const AssetLoadContext& c) const
    {
        if (!c.ID.IsValid() || c.Type != AssetType::GeometryCache)
            return AssetError {AssetErrorCode::InvalidArgument, "Invalid geometry cache context"};
        try
        {
            auto p     = GeometryCache::Read(c.Data, c.Size);
            p->assetID = c.ID;
            return p;
        }
        catch (const std::exception& e)
        {
            return AssetError {AssetErrorCode::InvalidData, e.what()};
        }
    }
    std::variant<SourceInventory, AssetError> GeometryCacheImporter::Inspect(const ImportContext& c) const
    {
        auto result = ReadProductFile(c.SourceFile, 1024ull * 1024 * 1024);
        if (auto error = std::get_if<AssetError>(&result))
            return *error;
        auto& bytes = std::get<std::vector<std::byte>>(result);
        try
        {
            GeometryCache::Read(bytes.data(), bytes.size());
        }
        catch (const std::exception& e)
        {
            return AssetError {AssetErrorCode::InvalidData, e.what()};
        }
        return SourceInventory {};
    }
    std::variant<ImportResult, AssetError> GeometryCacheImporter::Import(const ImportContext& c) const
    {
        if (!c.SourceID.IsValid() || !c.SourceFile.is_absolute() || !c.StagingDirectory.is_absolute() ||
            !c.Settings.empty())
            return AssetError {AssetErrorCode::InvalidArgument, "Invalid geometry cache import context"};
        auto result = ReadProductFile(c.SourceFile, 1024ull * 1024 * 1024);
        if (auto error = std::get_if<AssetError>(&result))
            return *error;
        auto& bytes = std::get<std::vector<std::byte>>(result);
        try
        {
            GeometryCache::Read(bytes.data(), bytes.size());
        }
        catch (const std::exception& e)
        {
            return AssetError {AssetErrorCode::InvalidData, e.what()};
        }
        auto ids = AllocateLocalIDs(c.PreviousLocalIDs, {"geometry:root"});
        if (auto error = std::get_if<AssetError>(&ids))
            return *error;
        ImportResult out;
        out.LocalIDs = std::get<LocalIDMap>(ids);
        auto local   = out.LocalIDs.at("geometry:root");
        out.Products.push_back({local, AssetType::GeometryCache, std::to_string(local) + ".kcache", {}});
        auto write = WriteProductFile(c.StagingDirectory / out.Products.front().StagedFile, bytes);
        if (auto error = std::get_if<AssetError>(&write))
            return *error;
        return out;
    }
} // namespace Kans
