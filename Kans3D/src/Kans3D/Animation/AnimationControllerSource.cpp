#include "kspch.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "AnimationProduct.h"
#include "AnimatorComponent.h"

namespace Kans
{
    namespace
    {
        constexpr size_t ControllerSourceLimit = 1024 * 1024;
        constexpr auto   ControllerHeader      = "Kans3DAnimationController";
    } // namespace

    std::variant<AnimationControllerData, AssetError> ReadAnimationControllerSource(const std::filesystem::path& path)
    {
        try
        {
            auto result = ReadProductFile(path, ControllerSourceLimit);
            if (auto error = std::get_if<AssetError>(&result))
                return *error;
            const auto& bytes = std::get<std::vector<std::byte>>(result);
            const auto  node  = YAML::Load(
                bytes.empty() ? std::string() : std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
            if (!node.IsMap() || node[ControllerHeader].as<int>(0) != 1)
                return AssetError {AssetErrorCode::InvalidData,
                                   "Missing or unsupported Kans3DAnimationController version"};
            return DecodeAnimationControllerNode(node);
        }
        catch (const std::exception& e)
        {
            return AssetError {AssetErrorCode::InvalidData, e.what()};
        }
    }

    std::variant<std::monostate, AssetError> WriteAnimationControllerSource(const std::filesystem::path&   path,
                                                                            const AnimationControllerData& data)
    {
        try
        {
            // The node codec validates before emitting any fields.
            YAML::Emitter out;
            out << EncodeAnimationControllerNode(data);
            if (!out.good())
                return AssetError {AssetErrorCode::InvalidData, out.GetLastError()};
            std::string source = std::string(ControllerHeader) + ": 1\n" + out.c_str() + "\n";
            if (source.size() > ControllerSourceLimit)
                return AssetError {AssetErrorCode::InvalidData, "Animation controller source exceeds 1 MiB"};
            auto temporary = path;
            temporary += "." + SourceAssetID::Generate().ToString() + ".tmp";
            const auto* begin   = reinterpret_cast<const std::byte*>(source.data());
            auto        written = WriteProductFile(temporary, {begin, begin + source.size()});
            if (auto error = std::get_if<AssetError>(&written))
                return *error;
            auto replaced = ReplaceProductCatalog(temporary, path);
            if (std::holds_alternative<AssetError>(replaced))
            {
                std::error_code ignored;
                std::filesystem::remove(temporary, ignored);
            }
            return replaced;
        }
        catch (const std::exception& e)
        {
            return AssetError {AssetErrorCode::InvalidData, e.what()};
        }
    }

    std::variant<std::filesystem::path, AssetError> ExportInlineController(const AnimatorComponent&     animator,
                                                                           const std::filesystem::path& directory,
                                                                           const std::string&           stem)
    {
        try
        {
            if (!animator.InlineController)
                return AssetError {AssetErrorCode::InvalidArgument, "Animator has no inline controller"};
            if (stem.empty() || stem == "." || stem == ".." || stem.find_first_of("/\\:") != std::string::npos ||
                stem.find('\0') != std::string::npos)
                return AssetError {AssetErrorCode::InvalidArgument, "Invalid controller filename"};
            auto path = directory / std::filesystem::u8path(stem + ".animcontroller");
            for (size_t suffix = 2; std::filesystem::exists(std::filesystem::symlink_status(path)); ++suffix)
                path = directory / std::filesystem::u8path(stem + std::to_string(suffix) + ".animcontroller");
            auto result = WriteAnimationControllerSource(path, *animator.InlineController);
            if (auto error = std::get_if<AssetError>(&result))
                return *error;
            return path;
        }
        catch (const std::exception& e)
        {
            return AssetError {AssetErrorCode::IoError, e.what()};
        }
    }
} // namespace Kans
