#pragma once
#include <map>
#include <variant>
#include <vector>
#include "Kans3D/Asset/Asset.h"
#include "Kans3D/Asset/AssetError.h"

namespace Kans
{
    bool        ValidStringKey(const std::string&);
    std::string CanonicalLocale(std::string);
    struct StringTable
    {
        std::string              DefaultLocale;
        std::vector<std::string> Locales;
        using Row = std::map<std::string, std::string>;
        std::map<std::string, Row> Entries;
        const Row::value_type*     Lookup(const std::string& key, std::string locale) const;
    };
    class StringTableAsset final : public Asset
    {
    public:
        explicit StringTableAsset(StringTable data) : Data(std::move(data)) {}
        static AssetType  GetStaticType() { return AssetType::StringTable; }
        AssetType         GetAssetType() const override { return GetStaticType(); }
        const StringTable Data;
    };
    void                                             PublishStringTableEdit(AssetID, Ref<const StringTableAsset>);
    Ref<const StringTableAsset>                      EditedStringTable(AssetID);
    std::variant<StringTable, AssetError>            ParseStringTable(const std::byte*, size_t);
    std::variant<std::string, AssetError>            SerializeStringTable(const StringTable&);
    std::variant<std::vector<std::byte>, AssetError> EncodeStringTableProduct(const StringTable&);
    std::variant<StringTable, AssetError>            DecodeStringTableProduct(const std::byte*, size_t);
} // namespace Kans
