#include "kspch.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/UI/UIAsset.h"
#include "Project.h"

namespace Kans
{
    PhysicsSettings        KansFileSystem::s_PhysicsSettings;
    const PhysicsSettings& KansFileSystem::GetProjectPhysicsSettings() { return s_PhysicsSettings; }
    std::filesystem::path  KansFileSystem::s_ProjectRoot, KansFileSystem::s_AssetFolder;

    void KansFileSystem::SetProjectPhysicsSettings(const PhysicsSettings& settings)
    {
        auto physics = settings;
        physics.Validate();
        s_PhysicsSettings = std::move(physics);
    }
    namespace
    {
        MeshLodSettings          s_ProjectMeshLod;
        TextureStreamingSettings s_ProjectTextureStreaming;
    } // namespace
    PictureSettings& KansFileSystem::Picture()
    {
        static PictureSettings settings;
        return settings;
    }

    PhysicsSettings2D& KansFileSystem::Physics2D()
    {
        static PhysicsSettings2D settings;
        return settings;
    }
    SortingSettings& KansFileSystem::Sorting()
    {
        static SortingSettings settings;
        return settings;
    }
    RenderLayerSettings& KansFileSystem::RenderLayers()
    {
        static RenderLayerSettings settings;
        return settings;
    }
    const MeshLodSettings& KansFileSystem::GetProjectMeshLodSettings() { return s_ProjectMeshLod; }
    void KansFileSystem::SetProjectMeshLodSettings(const MeshLodSettings& settings) { s_ProjectMeshLod = settings; }
    const TextureStreamingSettings& KansFileSystem::GetProjectTextureStreamingSettings()
    {
        return s_ProjectTextureStreaming;
    }
    void KansFileSystem::SetProjectTextureStreamingSettings(const TextureStreamingSettings& settings)
    {
        s_ProjectTextureStreaming = settings;
    }

    void KansFileSystem::SetProject(const ProjectConfig& config)
    {
        s_ProjectName = config.Name;
        SetProjectUIStyles(config.UIStyles);
        SetProjectPhysicsSettings(config.Physics);
        Physics2D() = config.Physics2D;
        SetProjectMeshLodSettings(config.MeshLod);
        RenderLayers() = config.RenderLayers;
        Picture()      = config.Picture;
        Sorting()      = config.Sorting;
        SetProjectTextureStreamingSettings(config.TextureStreaming);
        s_ProjectRoot = std::filesystem::absolute(config.RootDirectory).lexically_normal();
        s_AssetFolder = (s_ProjectRoot / config.AssetDirectory).lexically_normal();
    }
} // namespace Kans
