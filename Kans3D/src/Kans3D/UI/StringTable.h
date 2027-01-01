#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <map>
#include <variant>
#include <vector>
#include "Kans3D/Asset/Asset.h"
#include "Kans3D/Asset/AssetError.h"

namespace Kans
{
    KANS_API bool ValidStringKey(const std::string&);
    KANS_API std::string CanonicalLocale(std::string);
    struct StringTable
    {
        std::string              DefaultLocale;
        std::vector<std::string> Locales;
        using Row = std::map<std::string, std::string>;
        std::map<std::string, Row> Entries;
        KANS_API const Row::value_type* Lookup(const std::string& key, std::string locale) const;
    };
    class StringTableAsset final : public Asset
    {
    public:
        explicit StringTableAsset(StringTable data) : Data(std::move(data)) {}
        static AssetType  GetStaticType() { return AssetType::StringTable; }
        AssetType         GetAssetType() const override { return GetStaticType(); }
        const StringTable Data;
    };
    KANS_API void PublishStringTableEdit(AssetID, Ref<const StringTableAsset>);
    KANS_API Ref<const StringTableAsset> EditedStringTable(AssetID);
    KANS_API std::variant<StringTable, AssetError> ParseStringTable(const std::byte*, size_t);
    KANS_API std::variant<std::string, AssetError>   SerializeStringTable(const StringTable&);
    std::variant<std::vector<std::byte>, AssetError> EncodeStringTableProduct(const StringTable&);
    std::variant<StringTable, AssetError>            DecodeStringTableProduct(const std::byte*, size_t);
} // namespace Kans
