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

    namespace
    {
        struct StagedController
        {
            std::filesystem::path Path;
            bool                  Written = false;

            ~StagedController()
            {
                std::error_code ignored;
                if (Written)
                    std::filesystem::remove(Path, ignored);
            }

            std::optional<AssetError> Stage(const AnimationControllerData& data)
            {
                YAML::Emitter out;
                out << EncodeAnimationControllerNode(data);
                if (!out.good())
                    return AssetError {AssetErrorCode::InvalidData, out.GetLastError()};
                std::string source = std::string(ControllerHeader) + ": 1\n" + out.c_str() + "\n";
                if (source.size() > ControllerSourceLimit)
                    return AssetError {AssetErrorCode::InvalidData, "Animation controller source exceeds 1 MiB"};
                const auto* begin   = reinterpret_cast<const std::byte*>(source.data());
                auto        written = WriteProductFile(Path, {begin, begin + source.size()});
                if (auto error = std::get_if<AssetError>(&written))
                    return *error;
                Written = true;
                auto decoded = ReadAnimationControllerSource(Path);
                if (auto error = std::get_if<AssetError>(&decoded))
                    return *error;
                return {};
            }
        };

        std::filesystem::path TemporaryPath(const std::filesystem::path& directory)
        {
            return directory / ("." + SourceAssetID::Generate().ToString() + ".tmp");
        }
    } // namespace

    std::variant<std::monostate, AssetError> WriteAnimationControllerSource(const std::filesystem::path&   path,
                                                                            const AnimationControllerData& data)
    {
        try
        {
            StagedController staged {TemporaryPath(path.parent_path())};
            if (auto error = staged.Stage(data))
                return *error;
            return ReplaceProductCatalog(staged.Path, path);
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
            StagedController staged {TemporaryPath(directory)};
            if (auto error = staged.Stage(*animator.InlineController))
                return *error;
            auto path = directory / std::filesystem::u8path(stem + ".animcontroller");
            for (size_t suffix = 2;; ++suffix)
            {
                std::error_code error;
                std::filesystem::create_hard_link(staged.Path, path, error);
                if (!error)
                    return path;
                if (error != std::errc::file_exists)
                {
                    // Filesystems without hard links (FAT, exFAT, some network shares): move the staged
                    // file to a name no file holds yet.
                    std::error_code status;
                    if (!std::filesystem::exists(std::filesystem::symlink_status(path, status)) && !status)
                    {
                        std::error_code moved;
                        std::filesystem::rename(staged.Path, path, moved);
                        if (moved)
                            return AssetError {AssetErrorCode::IoError, moved.message()};
                        staged.Written = false;
                        return path;
                    }
                    if (status)
                        return AssetError {AssetErrorCode::IoError, status.message()};
                }
                path = directory / std::filesystem::u8path(stem + std::to_string(suffix) + ".animcontroller");
            }
        }
        catch (const std::exception& e)
        {
            return AssetError {AssetErrorCode::IoError, e.what()};
        }
    }
} // namespace Kans
