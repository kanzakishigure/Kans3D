#pragma once
#include <map>
#include <glm/glm.hpp>
#include "Kans3D/Asset/Runtime/TextureData.h"

namespace Kans
{
    bool ValidCursor(const TextureData&, glm::vec2 hotspot);

    class UICursors
    {
    public:
        using Handle         = std::shared_ptr<void>;
        virtual ~UICursors() = default;
        std::optional<Ref<const TextureAsset>> Picture(class AssetManager& assets, AssetID id);
        void Show(void* window, AssetID id, Ref<const TextureAsset> picture, glm::vec2 hotspot);

    protected:
        virtual Handle Create(unsigned width, unsigned height, unsigned char* pixels, glm::ivec2 hotspot);
        virtual void   Apply(void* window, void* cursor);

    private:
        std::weak_ptr<const class SpriteAsset> m_Frame;
        std::weak_ptr<const TextureAsset>      m_Sheet;
        Ref<const TextureAsset>                m_Crop;
        struct Entry
        {
            std::weak_ptr<const TextureAsset> Source;
            Handle                            Cursor;
        };
        std::map<std::tuple<AssetID, float, float>, Entry> m_Entries;
    };
} // namespace Kans
