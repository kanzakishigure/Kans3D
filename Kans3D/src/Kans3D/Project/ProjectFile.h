#pragma once
#include "Kans3D/Core/Base/Api.h"
#include "Kans3D/Physics/TwoD/PhysicsSettings2D.h"
#include <cstdint>
#include <glm/glm.hpp>
#include "Kans3D/Project/Project.h"
#include "Kans3D/Renderer/Camera/Picture.h"
#include "Kans3D/Renderer/View/RenderLayers.h"
#include "Kans3D/Renderer/View/Sorting.h"

namespace Kans
{
    std::optional<AssetError> EnsureProjectIgnoreRules(const std::filesystem::path& root);

    // How the shipped game opens its window.
    enum class GameWindowMode : uint8_t
    {
        Windowed,
        Fullscreen,
        WindowedFullscreen
    };
    inline constexpr const char* GameWindowModeNames[] = {"Windowed", "Fullscreen", "WindowedFullscreen"};

    struct ExportRoot
    {
        // Scene and folder paths are project relative. Asset is an exact product ID.
        std::string Kind, Value;
    };

    struct ProjectFile
    {
        std::map<std::string, bool> Plugins;
        std::map<std::string, AssetID> UIStyles;
        AssetID                     AudioBusLayout;
        AssetID                     AudioHRTF;
        AudioSpatializer            DefaultAudioSpatializer = AudioSpatializer::Panning;
        AudioOcclusionOverrides     DefaultAudioOcclusion;
        uint32_t                    MaxOcclusionRaysPerFrame = DefaultMaxOcclusionRaysPerFrame;
        uint32_t                    OcclusionStaleFrames     = DefaultOcclusionStaleFrames;
        PhysicsSettings       Physics;
        PhysicsSettings2D     Physics2D;
        MeshLodSettings             MeshLod;
        PictureSettings                Picture;
        RenderLayerSettings            RenderLayers;
        SortingSettings                Sorting;
        TextureStreamingSettings    TextureStreaming;
        // The shipped game's start-up window (a standalone player reads it; the editor does not).
        bool           RunInBackground = true;
        glm::uvec2     GameResolution {1920, 1080};
        GameWindowMode WindowMode = GameWindowMode::Windowed;
        std::string           Name;
        uint32_t              FormatVersion = 1;
        std::string             SavedEngineVersion, SavedEngineBuild;
        // A template may contain explicit empty strings instead of omitting these keys.
        bool HasEngineVersion = false, HasEngineBuild = false;
        std::filesystem::path StartupScene;
        std::vector<ExportRoot> AlwaysInclude;
        std::string             ExportKeyId;
        std::filesystem::path AssetDirectory = "assets";
        std::filesystem::path CacheDirectory = "Cache";
    };

    enum class ProjectVersion
    {
        Legacy,
        Compatible,
        Older,
        Newer,
        Unordered
    };
    KANS_API ProjectVersion CompareProjectVersion(const std::string& version, const std::string& engine);
    KANS_API ProjectVersion CompareProjectVersion(const std::string& version);
    KANS_API std::optional<AssetError> ProjectVersionProblem(const ProjectFile& project);
    // The caller must explicitly choose whether to preserve a sibling copy.
    [[nodiscard]] KANS_API std::optional<AssetError> UpgradeProject(const std::filesystem::path& file,
                                                                    const std::string&           expectedVersion,
                                                                    bool                         keepCopy,
                                                                    std::filesystem::path&       copy);

    // Usable as a folder and file name on every platform (no separators or Windows-reserved characters).
    KANS_API bool IsValidProjectName(const std::string& name);
    KANS_API bool IsProjectFileName(const std::filesystem::path& path);
    KANS_API std::optional<AssetError> ProjectAncestorProblem(const std::filesystem::path& root);
    enum class ProjectFileMode
    {
        Save,
        Create
    };
    enum class TemplateVersion
    {
        CurrentEngine,
        Preserve
    };
    KANS_API std::string ProjectSourceText(const ProjectFile& project,
                                           TemplateVersion    version = TemplateVersion::CurrentEngine);
    KANS_API             std::variant<ProjectFile, AssetError>
    ReadProjectSource(const std::filesystem::path& kproj, std::istream& input, bool recovery = false);
    [[nodiscard]] KANS_API std::variant<ProjectFile, AssetError> LoadProjectFile(const std::filesystem::path& kproj);
    [[nodiscard]] KANS_API                                       std::optional<AssetError>
                           SaveProjectFile(const std::filesystem::path& kproj,
                                           const ProjectFile&           project,
                                           ProjectFileMode              mode    = ProjectFileMode::Save,
                                           TemplateVersion              version = TemplateVersion::CurrentEngine);
    [[nodiscard]] KANS_API std::variant<std::filesystem::path, AssetError>
                           FindProjectFile(const std::filesystem::path& directory);
    KANS_API ProjectConfig MakeProjectConfig(const std::filesystem::path& root, const ProjectFile& project);
    [[nodiscard]] KANS_API std::variant<std::filesystem::path, AssetError>
                           CreateProjectFromTemplate(const std::filesystem::path& templateDir,
                                                     const std::filesystem::path& parentDir,
                                                     const std::string&           name,
                                                     TemplateVersion              version = TemplateVersion::CurrentEngine);
} // namespace Kans
