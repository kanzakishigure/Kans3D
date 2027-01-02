#include "kspch.h"
#include "UIImporter.h"
#include "Kans3D/Asset/Product/ModelProduct.h"
#include "Kans3D/Asset/Product/ShaderProduct.h"
#include "Kans3D/Asset/Product/TextureProduct.h"
#include "Kans3D/Asset/Loader/Loader.h"
#include "Kans3D/Asset/Runtime/SpriteAsset.h"
#include "Kans3D/Asset/Product/UIProduct.h"
#include "Kans3D/Asset/Runtime/MaterialBindings.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Kans3D/UI/StringTable.h"
#include "Kans3D/UI/UIInstance.h"
namespace Kans
{
    namespace
    {
        std::optional<AssetError> CheckMaterial(const ImportContext& c, AssetID id)
        {
            const auto invalid = [&](const std::string& reason) {
                return AssetError {AssetErrorCode::InvalidData, "UI Material " + id.ToString() + ": " + reason};
            };
            const auto found = c.ProductBytes.find(id);
            if (found == c.ProductBytes.end())
                return invalid("missing product");
            auto product = DecodeMaterialProduct(found->second.data(), found->second.size());
            if (auto error = std::get_if<AssetError>(&product))
                return invalid(error->Message);
            const auto& material = std::get<MaterialData>(product);
            auto        program  = c.ProductBytes.find(material.Shader);
            if (program == c.ProductBytes.end() || !material.Bindings)
                return invalid("a widget requires a UI shader and bindings");
            auto decoded = DecodeShaderProduct(program->second.data(), program->second.size());
            if (auto error = std::get_if<AssetError>(&decoded))
                return invalid(error->Message);
            const auto& shader = std::get<ShaderData>(decoded);
            if (shader.Domain != ShaderDomain::UI)
                return invalid("a widget requires a UI shader");
            auto packed =
                PackMaterialUniforms(material, shader.Reflection, *material.Bindings, 64 * 1024 * 1024, shader.Domain);
            if (auto error = std::get_if<AssetError>(&packed))
                return invalid(error->Message);
            for (const auto& entry : material.Textures)
            {
                auto texture = c.ProductBytes.find(entry.Texture);
                if (texture == c.ProductBytes.end() || std::holds_alternative<AssetError>(DecodeTextureProduct(
                                                           texture->second.data(), texture->second.size())))
                    return invalid("invalid texture " + entry.Texture.ToString());
            }
            return {};
        }

        std::variant<UIData, AssetError> Read(const ImportContext& c)
        {
            auto b = ReadProductFile(c.SourceFile, 16 * 1024 * 1024);
            if (auto e = std::get_if<AssetError>(&b))
                return *e;
            auto& v = std::get<std::vector<std::byte>>(b);
            return ParseUISource(v.data(), v.size());
        }
    } // namespace
    std::variant<SourceInventory, AssetError> UIImporter::Inspect(const ImportContext& c) const
    {
        auto r = Read(c);
        if (auto e = std::get_if<AssetError>(&r))
            return *e;
        auto&           d = std::get<UIData>(r);
        SourceInventory out;
        out.UI.emplace();
        std::function<void(const std::vector<UIWidget>&)> count = [&](const auto& nodes) {
            for (auto& n : nodes)
            {
                ++out.UI->WidgetCount;
                count(n.Children);
            }
        };
        count(d.Widgets);
        for (auto& [id, type] : UIDependencies(d))
            out.UI->ReferencedAssets.push_back(id);
        return out;
    }
    std::variant<ImportInputs, AssetError> UIImporter::DiscoverInputs(const ImportContext& c) const
    {
        return DiscoverInputs(c, {});
    }

    std::variant<ImportInputs, AssetError> UIImporter::DiscoverInputs(const ImportContext& c,
                                                                      const SourcePath&    source) const
    {
        auto r = Read(c);
        if (auto e = std::get_if<AssetError>(&r))
            return *e;
        ImportInputs inputs;
        auto&                     data = std::get<UIData>(r);
        std::map<AssetID, UIData> nested;
        auto                      resolve = [&](AssetID id) -> const UIData* {
            if (!source)
                return nullptr;
            auto found = nested.find(id);
            if (found != nested.end())
                return &found->second;
            ImportContext child;
            child.SourceFile = source(id.GetSourceID());
            if (child.SourceFile.empty())
                return nullptr;
            auto result = Read(child);
            if (auto* ui = std::get_if<UIData>(&result))
                return &nested.emplace(id, std::move(*ui)).first->second;
            return nullptr; // Building the required UI reports its source error.
        };
        std::map<AssetID, AssetType> dependencies;
        try
        {
            dependencies = UIDependencies(data, resolve);
        }
        catch (const std::exception& error)
        {
            return AssetError {AssetErrorCode::InvalidData, std::string("UI dependencies: ") + error.what()};
        }
        for (auto& [id, type] : dependencies)
        {
            if (id.GetSourceID() == c.SourceID)
                return AssetError {AssetErrorCode::InvalidData, "UI instance cycle: source references itself"};
            // Overrides may replace an exposed asset property. Its dependency closure
            // is needed during expansion before the exposed target can be resolved.
            if (type == AssetType::UIStyle)
                inputs.OptionalProducts[id] = type;
            else
                inputs.ProductsWithDependencies[id] = type;
        }
        return inputs;
    }
    std::variant<ImportResult, AssetError> UIImporter::Import(const ImportContext& c) const
    {
        if (!c.SourceID.IsValid() || !c.SourceFile.is_absolute() || !c.StagingDirectory.is_absolute() ||
            !c.Settings.empty())
            return AssetError {AssetErrorCode::InvalidArgument, "Invalid UI import context/settings"};
        try
        {
            std::error_code ec;
            auto            status = std::filesystem::symlink_status(c.StagingDirectory, ec);
            if (ec || !std::filesystem::is_directory(status) || std::filesystem::is_symlink(status) ||
                !std::filesystem::is_empty(c.StagingDirectory, ec) || ec)
                return AssetError {AssetErrorCode::InvalidArgument, "UI staging must be empty and exclusive"};
            auto r = Read(c);
            if (auto e = std::get_if<AssetError>(&r))
                return *e;
            auto d   = std::get<UIData>(std::move(r));
            auto ids = AllocateLocalIDs(c.PreviousLocalIDs, {RootObjectKey});
            if (auto e = std::get_if<AssetError>(&ids))
                return *e;
            ImportResult out;
            out.LocalIDs                                = std::get<LocalIDMap>(ids);
            auto                                  local = out.LocalIDs.at(RootObjectKey);
            std::map<AssetID, Ref<const UIAsset>> nested;
            for (auto& [id, bytes] : c.ProductBytes)
            {
                auto decoded = DecodeUIProduct(bytes.data(), bytes.size());
                if (auto ui = std::get_if<UIData>(&decoded))
                {
                    auto a     = CreateRef<UIAsset>(std::move(*ui));
                    a->assetID = id;
                    nested[id] = a;
                }
            }
            auto root     = CreateRef<UIAsset>(d);
            root->assetID = {c.SourceID, local};
            UIInstance instance(root, [&](AssetID id) -> Ref<const UIAsset> {
                return id == root->assetID ? root : nested.count(id) ? nested.at(id) : Ref<const UIAsset>();
            });
            auto       expanded = instance.Refresh();
            if (auto e = std::get_if<AssetError>(&expanded))
                return *e;
            auto dependencies = UIDependencies(d, [&](AssetID id) -> const UIData* {
                auto found = nested.find(id);
                return found == nested.end() ? nullptr : &found->second->GetData();
            });
            // Scalar override names are local to the referenced UI. Resolve them after expansion.
            const auto overrides = [&](auto&& self, const std::vector<UIWidget>& nodes) -> void {
                for (const auto& node : nodes)
                {
                    if (node.Type == UIWidgetType::ListView)
                    {
                        auto id = AssetID::FromString(UIProperty<std::string>(node, "ItemTemplate", ""));
                        if (id.IsValid())
                        {
                            auto entry = nested.find(id);
                            if (entry == nested.end())
                                throw std::runtime_error("Missing UI item template for " + node.Name + ": " +
                                                         id.ToString());
                            UIInstance row(entry->second, [&](AssetID asset) -> Ref<const UIAsset> {
                                auto found = nested.find(asset);
                                return found == nested.end() ? nullptr : found->second;
                            });
                            auto       loaded = row.Refresh();
                            if (auto error = std::get_if<AssetError>(&loaded))
                                throw std::runtime_error("Item template for " + node.Name + ": " + error->Message);
                            auto check = [&](auto&& visit, const std::vector<UIRuntimeWidget>& children) -> void {
                                for (const auto& child : children)
                                {
                                    if (child.List)
                                        throw std::runtime_error("Item template for " + node.Name +
                                                                 " cannot contain another List View: " + child.Path);
                                    visit(visit, child.Children);
                                }
                            };
                            check(check, row.Widgets());
                        }
                    }
                    if (node.Type == UIWidgetType::UIInstance && node.Properties["Overrides"])
                    {
                        const auto child = AssetID::FromString(node.Properties["UI"].as<std::string>());
                        for (const auto& exposed : nested.at(child)->GetData().Exposed)
                        {
                            const YAML::Node values = node.Properties["Overrides"];
                            const YAML::Node value  = values[exposed.Name];
                            if (!value || !value.IsScalar())
                                continue;
                            const auto id = AssetID::FromString(value.Scalar());
                            if (!id.IsValid())
                                continue;
                            if (exposed.Property == "StringTable")
                            {
                                const auto& bytes = c.ProductBytes.at(id);
                                if (std::holds_alternative<AssetError>(
                                        DecodeStringTableProduct(bytes.data(), bytes.size())))
                                    throw std::runtime_error(node.Name + "." + exposed.Name +
                                                             " requires a string table");
                                dependencies[id] = AssetType::StringTable;
                            }
                            if (exposed.Property == "Material")
                                dependencies[id] = AssetType::Material;
                            if (exposed.Property == "Texture" || exposed.Property == "GamepadTexture" ||
                                exposed.Property == "CursorTexture")
                            {
                                const auto& bytes = c.ProductBytes.at(id);
                                if (std::holds_alternative<AssetError>(
                                        DecodeTextureProduct(bytes.data(), bytes.size())) &&
                                    std::holds_alternative<AssetError>(Loader<SpriteAsset>().Load(
                                        {id, AssetType::Sprite, bytes.data(), bytes.size()})))
                                    throw std::runtime_error(node.Name + "." + exposed.Name + " requires Texture " +
                                                             id.ToString());
                            }
                        }
                    }
                    self(self, node.Children);
                }
            };
            overrides(overrides, d.Widgets);
            std::vector<AssetID> deps;
            for (auto& [id, type] : dependencies)
            {
                if (type == AssetType::UIStyle && !c.ProductBytes.count(id))
                    continue;
                if (!c.ProductBytes.count(id))
                    return AssetError {AssetErrorCode::NotFound, "UI referenced Product unavailable: " + id.ToString()};
                if (type == AssetType::Material)
                    if (auto error = CheckMaterial(c, id))
                        return *error;
                deps.push_back(id);
            }
            auto bytes = EncodeUIProduct(d);
            if (auto e = std::get_if<AssetError>(&bytes))
                return *e;
            out.Products.push_back({local, AssetType::UI, std::to_string(local) + ".kuib", deps});
            auto written = WriteProductFile(c.StagingDirectory / out.Products[0].StagedFile,
                                            std::get<std::vector<std::byte>>(bytes));
            if (auto e = std::get_if<AssetError>(&written))
                return *e;
            return out;
        }
        catch (const std::exception& e)
        {
            return AssetError {AssetErrorCode::InvalidData, std::string("UI import: ") + e.what()};
        }
    }
    namespace
    {
        std::variant<YAML::Node, AssetError> ReadStyle(const ImportContext& c)
        {
            auto result = ReadProductFile(c.SourceFile, 16 * 1024 * 1024);
            if (auto error = std::get_if<AssetError>(&result))
                return *error;
            const auto& bytes = std::get<std::vector<std::byte>>(result);
            return ParseUIStyle(bytes.data(), bytes.size());
        }
    }
    std::variant<SourceInventory, AssetError> UIStyleImporter::Inspect(const ImportContext& c) const
    {
        auto source = ReadStyle(c);
        if (auto error = std::get_if<AssetError>(&source))
            return *error;
        SourceInventory inventory;
        inventory.UI.emplace();
        for (const auto& entry : UIStyleDependencies(std::get<YAML::Node>(source)))
            inventory.UI->ReferencedAssets.push_back(entry.first);
        return inventory;
    }
    std::variant<ImportInputs, AssetError> UIStyleImporter::DiscoverInputs(const ImportContext& c) const
    {
        auto source = ReadStyle(c);
        if (auto error = std::get_if<AssetError>(&source))
            return *error;
        ImportInputs inputs;
        inputs.ProductsWithDependencies = UIStyleDependencies(std::get<YAML::Node>(source));
        return inputs;
    }
    std::variant<ImportResult, AssetError> UIStyleImporter::Import(const ImportContext& c) const
    {
        if (!c.SourceID.IsValid() || !c.SourceFile.is_absolute() || !c.StagingDirectory.is_absolute() ||
            !c.Settings.empty())
            return AssetError {AssetErrorCode::InvalidArgument, "Invalid UIStyle import context/settings"};
        auto source = ReadStyle(c);
        if (auto error = std::get_if<AssetError>(&source))
            return *error;
        auto ids = AllocateLocalIDs(c.PreviousLocalIDs, {RootObjectKey});
        if (auto error = std::get_if<AssetError>(&ids))
            return *error;
        ImportResult out;
        out.LocalIDs = std::get<LocalIDMap>(ids);
        const auto local = out.LocalIDs.at(RootObjectKey);
        std::vector<AssetID> deps;
        const YAML::Node root = std::get<YAML::Node>(source);
        for (const auto& entry : UIStyleDependencies(root))
        {
            if (entry.second == AssetType::Material)
                if (auto error = CheckMaterial(c, entry.first))
                    return *error;
            deps.push_back(entry.first);
        }
        auto encoded = SerializeUIStyle(root);
        if (auto error = std::get_if<AssetError>(&encoded))
            return *error;
        const auto& bytes = std::get<std::string>(encoded);
        const auto* data = reinterpret_cast<const std::byte*>(bytes.data());
        out.Products.push_back({local, AssetType::UIStyle, std::to_string(local) + ".kuistyleb", deps});
        auto written = WriteProductFile(c.StagingDirectory / out.Products.front().StagedFile,
                                        std::vector<std::byte>(data, data + bytes.size()));
        if (auto error = std::get_if<AssetError>(&written))
            return *error;
        return out;
    }
} // namespace Kans
