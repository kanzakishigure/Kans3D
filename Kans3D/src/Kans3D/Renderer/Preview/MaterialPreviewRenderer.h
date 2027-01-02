#pragma once
#include "Kans3D/Core/Base/Api.h"
#include "Kans3D/Renderer/Resource/RenderAssetCache.h"
#include "Kans3D/Renderer/Resource/SelectionTools.h"
#include "Kans3D/Renderer/Features/RenderFeature.h"
#include "Kans3D/Renderer/View/RenderWorld.h"
#include "Kans3D/Renderer/Renderer.h"
#include "Kans3D/Renderer/View/ViewTarget.h"

namespace Kans
{
    enum class MaterialPreviewShape
    {
        Sphere,
        Cube,
        Plane
    };
    struct MaterialPreviewOptions
    {
        glm::uvec2           Size {256, 256};
        MaterialPreviewShape Shape = MaterialPreviewShape::Sphere;
        // Object rotation in radians: yaw about +Y, then pitch about +X.
        glm::vec2 Rotation {0.0f};
        float     Exposure = 0.8f;
        std::optional<ClusterMode> ClusterCulling;
        float                      Time = 0;
        static float               PreviewTime(const ShaderData* shader, float time)
        {
            return shader && ReadsUITime(*shader) ? time : 0;
        }
    };
    struct MaterialPreviewResult
    {
        uintptr_t Texture  = 0;
        bool     Complete = false;
    };
    struct MaterialPreviewImageResult
    {
        RenderHardware::Handle<RenderHardware::Texture> Target;
        bool                                            Complete = false;
    };
    struct MaterialThumbnail
    {
        glm::uvec2 Size {};
        // RGBA8, tightly packed, top row first; alpha is always 255.
        std::vector<uint8_t> Pixels;
    };

    // Render thread only. Owns a dedicated world, target and background feature;
    // independent of any viewport.
    class PreviewBackgroundFeature;
    class MaterialPreviewRenderer
    {
    public:
        KANS_API MaterialPreviewRenderer(std::shared_ptr<Renderer>            renderer,
                                         std::shared_ptr<RenderAssetCache>    assets,
                                         std::shared_ptr<EnvironmentLighting> environment = {});
        // Rebind project resources without sharing any viewport state.
        void SetResources(std::shared_ptr<RenderAssetCache> assets, std::shared_ptr<EnvironmentLighting> environment)
        {
            m_Assets      = std::move(assets);
            m_Environment = std::move(environment);
        }
        KANS_API ~MaterialPreviewRenderer();
        MaterialPreviewRenderer(const MaterialPreviewRenderer&)            = delete;
        MaterialPreviewRenderer& operator=(const MaterialPreviewRenderer&) = delete;

        // nullptr selects Standard. Requires a cache lease, including for resolved inputs.
        // Texture belongs to this instance, valid until its next Render/RenderThumbnail or destruction.
        // Complete means every assigned asset and GPU upload was ready.
        // Unassigned samplers use declared fallbacks and are complete; unavailable assigned assets are not.
        MaterialPreviewResult
        Render(const MaterialData& material, const ShaderData* shader, const MaterialPreviewOptions& options = {});
        MaterialPreviewResult Render(AssetID material, const MaterialPreviewOptions& options = {});
        // CPU preparation may run alongside a frame. Mesh previews use the same target and checker as materials.
        static KANS_API void                                   PrepareMeshShaders();
        static KANS_API void                                   SetPreviewLight(RenderWorld& world);
        static constexpr float                                 PreviewExposure = 0.8f;
        KANS_API void SetMeshes(std::vector<RenderWorld::DrawProxy> draws, std::vector<ViewSprite> sprites = {});
        KANS_API MaterialPreviewImageResult                    RenderMeshes(RenderCamera camera, glm::uvec2 size);
        const RenderWorld&    GetWorld() const { return m_World; }
        const ViewTarget&     GetViewTarget() const { return *m_Target; }
        const RenderHardware::Handle<RenderHardware::Texture>& GetHDRTarget() const { return m_Target->GetHDR(); }
        // Offscreen rendering exposes a neutral image, without exporting it to the UI.
        KANS_API MaterialPreviewImageResult RenderImage(const MaterialData&           material,
                                                        const ShaderData*             shader,
                                                        const MaterialPreviewOptions& options = {});
        KANS_API MaterialPreviewImageResult RenderImage(AssetID material, const MaterialPreviewOptions& options = {});
        // No image while material/shader/assigned textures are missing, loading or failed.
        KANS_API std::optional<MaterialThumbnail> RenderThumbnail(AssetID                       material,
                                                                  const MaterialPreviewOptions& options = {});

    private:
        MaterialPreviewImageResult RenderImageUnchecked(const MaterialData&           material,
                                                        const ShaderData*             source,
                                                        const MaterialPreviewOptions& options);
        MaterialPreviewImageResult RenderImageUnchecked(AssetID material, const MaterialPreviewOptions& options);
        MaterialPreviewImageResult                       Draw(const GpuShader&              shader,
                                                              const GpuMaterialBindings&    bindings,
                                                              const MaterialPreviewOptions& options,
                                                              bool                          complete);
        bool                                  Resize(glm::uvec2 size);
        std::shared_ptr<RenderAssetCache>                m_Assets;
        std::shared_ptr<EnvironmentLighting>             m_Environment;
        RenderWorld                                      m_World;
        std::vector<ViewSprite>                          m_Sprites;
        RenderFeatureSet                                 m_Features;
        PreviewBackgroundFeature*                        m_Background = nullptr;
        glm::uvec2                            m_Size {};
        std::shared_ptr<RenderHardware::Device>          m_Device;
        std::shared_ptr<Renderer>                        m_Renderer;
        std::unique_ptr<ViewTarget>                      m_Target;
        std::array<std::optional<GpuMesh>, 3> m_Shapes;

        std::optional<ShaderData>             m_ShaderSource;
        Scope<GpuShader>                      m_Shader;
        std::shared_ptr<GpuShader>            m_ResolvedShader;
    };
} // namespace Kans
