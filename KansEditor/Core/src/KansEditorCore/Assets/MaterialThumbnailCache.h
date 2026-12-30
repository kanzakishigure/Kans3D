#pragma once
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
        explicit MaterialThumbnailCache(std::filesystem::path                cacheDirectory,
                                        std::shared_ptr<EnvironmentLighting> environment = {});
        ~MaterialThumbnailCache();

        // Choices already contain canonical physical paths, including mounted sources.
        void           Publish(const AssetRegistry&                  registry,
                               const std::vector<EditorAssetChoice>& choices,
                               const std::string&                    target);
        Ref<Texture2D> Get(const std::filesystem::path& file, uint32_t size);
        Ref<Texture2D> Get(AssetID id, uint32_t size);
        // After all panels have requested their visible cards.
        void Update(bool settled, const Render& render, bool allowPrefabs = true);
        std::vector<uint8_t> RenderPrefab(AssetManager& assets, AssetID id, uint32_t size);
        bool Broken(const std::filesystem::path& file) const;
        struct Statistics
        {
            size_t SourceVisits = 0, DiskRequests = 0, Renders = 0;
            bool VisiblePending = false;
        };
        Statistics Stats() const;

    private:
        struct State;
        Scope<State> m_State;
    };
} // namespace Kans
