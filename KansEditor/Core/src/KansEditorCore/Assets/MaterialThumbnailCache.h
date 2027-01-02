#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <functional>
#include "Kans3D/Renderer/Resource/Texture.h"
#include "KansEditorCore/Assets/EditorAssetChoice.h"

namespace Kans
{
    class AssetRegistry;
    class AssetManager;
    struct EnvironmentLighting;

    // Rendered pictures of materials, particle systems and emitters.
    class MaterialThumbnailCache
    {
    public:
        static bool HasThumbnail(AssetType type)
        {
            return type == AssetType::Prefab || type == AssetType::Material || type == AssetType::VfxSystem || type == AssetType::VfxEmitter;
        }
        using Render = std::function<std::vector<uint8_t>(AssetID, uint32_t)>;
        explicit KANS_EDITOR_API MaterialThumbnailCache(std::filesystem::path                cacheDirectory,
                                                        std::shared_ptr<EnvironmentLighting> environment = {});
        KANS_EDITOR_API ~MaterialThumbnailCache();

        // Choices already contain canonical physical paths, including mounted sources.
        KANS_EDITOR_API void Publish(const AssetRegistry&                  registry,
                                     const std::vector<EditorAssetChoice>& choices,
                                     const std::string&                    target);
        KANS_EDITOR_API Ref<Texture2D> Get(const std::filesystem::path& file, uint32_t size);
        KANS_EDITOR_API Ref<Texture2D> Get(AssetID id, uint32_t size);
        // After all panels have requested their visible cards.
        KANS_EDITOR_API void Update(bool settled, const Render& render, bool allowPrefabs = true);
        KANS_EDITOR_API std::vector<uint8_t> RenderPrefab(AssetManager& assets, AssetID id, uint32_t size);
        KANS_EDITOR_API bool                 Broken(const std::filesystem::path& file) const;
        struct Statistics
        {
            size_t SourceVisits = 0, DiskRequests = 0, Renders = 0;
            bool VisiblePending = false;
        };
        KANS_EDITOR_API Statistics Stats() const;

    private:
        struct State;
        Scope<State> m_State;
    };
} // namespace Kans
