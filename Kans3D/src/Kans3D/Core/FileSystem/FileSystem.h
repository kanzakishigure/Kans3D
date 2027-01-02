#pragma once
#include "Kans3D/Core/Base/Api.h"

#include <filesystem>
#include <functional>
#include <optional>
#include "Kans3D/Core/ByteBuffer.h"

namespace Kans
{
    class ProjectConfig;
    struct PictureSettings;
    struct RenderLayerSettings;
    struct SortingSettings;
    struct MeshLodSettings;
    struct TextureStreamingSettings;
    struct PhysicsSettings;
    struct PhysicsSettings2D;

    class FileSystemSpecification
    {
    public:
        FileSystemSpecification(const std::filesystem::path& configPath);

    private:
        void ReadConfig();

    private:
        std::filesystem::path m_ResoucesDir;
        std::filesystem::path m_FontsPath;
        std::filesystem::path m_ScriptAssemblyPath;
        std::filesystem::path m_ShaderCachePath;
        std::string           m_RenderBackend;

        std::filesystem::path m_ConfigPath;

        friend class KansFileSystem;
    };

    class KansFileSystem
    {
    public:
        static KANS_API void Init(const std::filesystem::path& configPath);
        static KANS_API void ShutDown();

        static KANS_API std::filesystem::path GetExecutablePath();
        static std::filesystem::path GetExecutableDirectory() { return GetExecutablePath().parent_path(); }
        static KANS_API bool                  IsEditorRoot(const std::filesystem::path& dir);
        static KANS_API std::optional<std::filesystem::path> FindEditorRoot(const std::filesystem::path& executableDir,
                                                                            const std::filesystem::path& currentDir);

        // scope cache
        static void BenginCacheFile() { InitFileCache(); }
        static void EndCacheFile() { ResetFileCache(); }

        static KANS_API bool Exists(const std::string& filepath);
        static KANS_API bool Exists(const std::filesystem::path& filepath);

        static KANS_API bool CreateDirectories(std::string directory);
        static KANS_API bool CreateDirectories(const std::filesystem::path& directory);

        static KANS_API Buffer ReadBytes(const std::filesystem::path& path);
        static KANS_API std::string ReadFileSkipBOM(const std::filesystem::path& path);

    public:
        static const std::filesystem::path& GetShaderCacheFolder() { return s_Specification->m_ShaderCachePath; }

        static KANS_API void                            SetProject(const ProjectConfig& config);
        static KANS_API const MeshLodSettings&          GetProjectMeshLodSettings();
        static KANS_API PictureSettings&                Picture();
        static KANS_API RenderLayerSettings&            RenderLayers();
        static KANS_API SortingSettings&                Sorting();
        static KANS_API void                            SetProjectMeshLodSettings(const MeshLodSettings& settings);
        static KANS_API const TextureStreamingSettings& GetProjectTextureStreamingSettings();
        static KANS_API void               SetProjectTextureStreamingSettings(const TextureStreamingSettings& settings);
        static KANS_API PhysicsSettings2D& Physics2D();
        static KANS_API const PhysicsSettings& GetProjectPhysicsSettings();
        // Replaces the project's physics settings (validated; throws std::invalid_argument and keeps
        // the current ones when invalid). Worlds created afterwards use them.
        static KANS_API void                SetProjectPhysicsSettings(const PhysicsSettings& settings);
        static const std::string& GetProjectName() { return s_ProjectName; }
        static const std::filesystem::path& GetProjectRoot() { return s_ProjectRoot; }
        static const std::filesystem::path& GetAssetFolder() { return s_AssetFolder; }
        static const std::filesystem::path& GetFontsFolder() { return s_Specification->m_FontsPath; }
        static KANS_API std::filesystem::path GetScriptAssemblyPath();

        static const std::filesystem::path& GetResoucesFolder() { return s_Specification->m_ResoucesDir; }

    private:
        static KANS_API void InitFileCache();
        static KANS_API void ResetFileCache();

    private:
        static PhysicsSettings          s_PhysicsSettings;
        static KANS_API FileSystemSpecification* s_Specification;
        static KANS_API std::string s_ProjectName;
        static KANS_API std::filesystem::path s_ProjectRoot, s_AssetFolder;
    };

    // in scope we will load file from fileCache
    // but ScopeFileCacher is not thread-safe
    // because the KansFileSystem is not thread-safe
    class ScopeFileCacher
    {
        ScopeFileCacher() { KansFileSystem::BenginCacheFile(); }
        ~ScopeFileCacher() { KansFileSystem::EndCacheFile(); }
    };
} // namespace Kans
