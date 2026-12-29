#pragma once
#include <filesystem>
#include <memory>
#include <string>
#include <vector>
#include "Kans3D/Asset/Asset.h"

namespace Kans
{
    // A published Product the editor can reference from components.
    struct EditorAssetChoice
    {
        AssetID               ID;
        AssetType             Type = AssetType::None;
        std::string           Name;
        std::filesystem::path SourcePath; // Absolute path of the source file.
        // False for a file nothing was made of yet: ID is the one its asset will have, invalid when only
        // the import can tell what is inside, as with models.
        bool Imported = true;
    };

    // One immutable list per refresh. Panels and open documents keep the same snapshot.
    class AssetChoiceList
    {
        using List = std::vector<EditorAssetChoice>;
        std::shared_ptr<List> m_Items;

    public:
        AssetChoiceList() = default;
        AssetChoiceList(List items) : m_Items(std::make_shared<List>(std::move(items))) {}
        AssetChoiceList(std::initializer_list<EditorAssetChoice> items) : AssetChoiceList(List(items)) {}

        const List& Items() const
        {
            static const List empty;
            return m_Items ? *m_Items : empty;
        }
        operator const List&() const { return Items(); }
        auto begin() const { return Items().begin(); }
        auto end() const { return Items().end(); }

        void push_back(EditorAssetChoice choice)
        {
            if (!m_Items || m_Items.use_count() != 1)
                m_Items = std::make_shared<List>(Items());
            m_Items->push_back(std::move(choice));
        }
    };
} // namespace Kans
