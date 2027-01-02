#include "kspch.h"
#include "StringTable.h"
#include <set>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Asset/Loader/Loader.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Import/UIImporter.h"

namespace Kans
{
    namespace
    {
        constexpr size_t PayloadLimit = 16 * 1024 * 1024;
        bool             Letter(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }
        bool             Digit(char c) { return c >= '0' && c <= '9'; }
        void             Check(bool ok, const std::string& message)
        {
            if (!ok)
                throw std::runtime_error(message);
        }
        bool ValidBytes(std::string_view s)
        {
            for (size_t i = 0; i < s.size();)
            {
                unsigned char c = s[i++];
                if (!c || c >= 0xf5 || (c >= 0x80 && c < 0xc2))
                    return false;
                if (c < 0x80)
                    continue;
                size_t count = c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
                if (s.size() - i < count)
                    return false;
                unsigned char next = s[i];
                if ((c == 0xe0 && next < 0xa0) || (c == 0xed && next >= 0xa0) || (c == 0xf0 && next < 0x90) ||
                    (c == 0xf4 && next >= 0x90))
                    return false;
                while (count--)
                    if ((s[i++] & 0xc0) != 0x80)
                        return false;
            }
            return true;
        }
        std::string Scalar(const YAML::Node& n)
        {
            Check(n.IsScalar(), "Expected a string");
            return n.Scalar();
        }
    } // namespace
    bool ValidStringKey(const std::string& s)
    {
        return !s.empty() && s.size() <= 128 && std::all_of(s.begin(), s.end(), [](char c) {
            return Letter(c) || Digit(c) || c == '_' || c == '.' || c == '-';
        });
    }
    std::string CanonicalLocale(std::string s)
    {
        for (size_t start = 0;;)
        {
            auto end    = s.find('-', start);
            auto length = (end == std::string::npos ? s.size() : end) - start;
            if (length < 2 || length > (start ? 8u : 3u))
                return {};
            bool alpha = true;
            for (size_t j = 0; j < length; ++j)
            {
                char& c = s[start + j];
                if (!Letter(c))
                {
                    if (!start || !Digit(c))
                        return {};
                    alpha = false;
                }
                if (c >= 'A' && c <= 'Z')
                    c += 'a' - 'A';
            }
            if (start && alpha && (length == 2 || length == 4))
            {
                s[start] -= 'a' - 'A';
                if (length == 2)
                    s[start + 1] -= 'a' - 'A';
            }
            if (end == std::string::npos)
                return s;
            start = end + 1;
        }
    }
    const StringTable::Row::value_type* StringTable::Lookup(const std::string& key, std::string locale) const
    {
        auto row = Entries.find(key);
        if (row == Entries.end())
            return nullptr;
        locale = CanonicalLocale(std::move(locale));
        while (!locale.empty())
        {
            auto found = row->second.find(locale);
            if (found != row->second.end())
                return &*found;
            auto split = locale.rfind('-');
            if (split == std::string::npos)
                break;
            locale.resize(split);
        }
        auto fallback = row->second.find(DefaultLocale);
        return fallback == row->second.end() ? nullptr : &*fallback;
    }
    std::variant<StringTable, AssetError> ParseStringTable(const std::byte* data, size_t size)
    try
    {
        Check(data && size && size <= PayloadLimit, "Expected 1 byte to 16 MiB");
        std::string source(reinterpret_cast<const char*>(data), size);
        Check(ValidBytes(source), "Expected UTF-8 without NUL");
        auto documents = YAML::LoadAll(source);
        Check(documents.size() == 1, "Expected one document");
        const YAML::Node      root = documents.front();
        std::set<std::string> fields {"Version", "Locales", "DefaultLocale", "Entries"};
        Check(root.IsMap(), "Expected a map");
        for (const auto& item : root)
            Check(fields.erase(Scalar(item.first)) == 1, "Unknown or duplicate field " + Scalar(item.first));
        Check(fields.empty() && Scalar(root["Version"]) == "1", "Expected version 1 and all fields");
        StringTable      table;
        const YAML::Node locales = root["Locales"], entries = root["Entries"];
        Check(locales.IsSequence() && locales.size() && locales.size() <= 64, "Expected 1 to 64 languages");
        std::set<std::string> declared;
        for (const auto& item : locales)
        {
            auto tag = CanonicalLocale(Scalar(item));
            Check(!tag.empty() && declared.insert(tag).second, "Invalid or duplicate language " + Scalar(item));
            table.Locales.push_back(tag);
        }
        table.DefaultLocale = CanonicalLocale(Scalar(root["DefaultLocale"]));
        Check(declared.count(table.DefaultLocale), "Undeclared default language");
        Check(entries.IsMap() && entries.size() <= 100000, "Expected up to 100000 entries");
        size_t decoded = 0;
        for (const auto& item : entries)
        {
            auto key = Scalar(item.first);
            Check(ValidStringKey(key) && item.second.IsMap(), "Invalid entry " + key);
            auto [it, inserted] = table.Entries.try_emplace(key);
            Check(inserted, "Duplicate key " + key);
            decoded += key.size();
            for (const auto& cell : item.second)
            {
                auto tag = CanonicalLocale(Scalar(cell.first));
                Check(declared.count(tag), "Undeclared language for " + key);
                auto value = Scalar(cell.second);
                decoded += value.size() + tag.size();
                Check(decoded <= PayloadLimit && value.size() <= 65536 && ValidBytes(value),
                      "Invalid or oversized translation for " + key);
                Check(it->second.emplace(tag, std::move(value)).second, "Duplicate language for " + key);
            }
            Check(it->second.count(table.DefaultLocale), "Missing default translation for " + key);
        }
        return table;
    }
    catch (const std::exception& e)
    {
        return AssetError {AssetErrorCode::InvalidData, std::string("String table: ") + e.what()};
    }
    std::variant<std::string, AssetError> SerializeStringTable(const StringTable& table)
    try
    {
        YAML::Emitter out;
        out << YAML::BeginMap << YAML::Key << "Version" << YAML::Value << 1 << YAML::Key << "DefaultLocale"
            << YAML::Value << CanonicalLocale(table.DefaultLocale) << YAML::Key << "Locales" << YAML::Value
            << YAML::Flow << YAML::BeginSeq;
        for (const auto& tag : table.Locales)
            out << CanonicalLocale(tag);
        out << YAML::EndSeq << YAML::Key << "Entries" << YAML::Value << YAML::BeginMap;
        for (const auto& [key, row] : table.Entries)
        {
            out << YAML::Key << YAML::DoubleQuoted << key << YAML::Value << YAML::BeginMap;
            for (const auto& [tag, value] : row)
                out << YAML::Key << CanonicalLocale(tag) << YAML::Value << YAML::DoubleQuoted << value;
            out << YAML::EndMap;
        }
        out << YAML::EndMap << YAML::EndMap;
        Check(out.good(), out.GetLastError());
        auto checked = ParseStringTable(reinterpret_cast<const std::byte*>(out.c_str()), out.size());
        if (auto error = std::get_if<AssetError>(&checked))
            return *error;
        return std::string(out.c_str(), out.size());
    }
    catch (const std::exception& e)
    {
        return AssetError {AssetErrorCode::InvalidData, e.what()};
    }
    std::variant<std::vector<std::byte>, AssetError> EncodeStringTableProduct(const StringTable& table)
    {
        auto encoded = SerializeStringTable(table);
        if (auto error = std::get_if<AssetError>(&encoded))
            return *error;
        const auto&            source = std::get<std::string>(encoded);
        std::vector<std::byte> bytes;
        for (uint32_t word : {0x4254534bu, 1u, uint32_t(AssetType::StringTable), uint32_t(source.size())})
            for (int shift = 0; shift < 32; shift += 8)
                bytes.push_back(std::byte((word >> shift) & 255));
        auto begin = reinterpret_cast<const std::byte*>(source.data());
        bytes.insert(bytes.end(), begin, begin + source.size());
        return bytes;
    }
    std::variant<StringTable, AssetError> DecodeStringTableProduct(const std::byte* data, size_t size)
    {
        auto word = [&](size_t offset) {
            uint32_t value = 0;
            for (int i = 0; i < 4; ++i)
                value |= uint32_t(data[offset + i]) << (8 * i);
            return value;
        };
        if (!data || size < 16 || word(0) != 0x4254534b || word(4) != 1 ||
            word(8) != uint32_t(AssetType::StringTable) || word(12) != size - 16)
            return AssetError {AssetErrorCode::InvalidData, "Invalid string table header"};
        return ParseStringTable(data + 16, size - 16);
    }
    std::variant<Ref<StringTableAsset>, AssetError> Loader<StringTableAsset>::Load(const AssetLoadContext& c) const
    {
        if (!c.ID.IsValid() || c.Type != AssetType::StringTable)
            return AssetError {AssetErrorCode::InvalidArgument, "Invalid string table load input"};
        auto result = DecodeStringTableProduct(c.Data, c.Size);
        if (auto error = std::get_if<AssetError>(&result))
            return *error;
        auto asset     = CreateRef<StringTableAsset>(std::get<StringTable>(std::move(result)));
        asset->assetID = c.ID;
        return asset;
    }
    static std::variant<StringTable, AssetError> ReadTable(const ImportContext& c)
    {
        auto source = ReadProductFile(c.SourceFile, PayloadLimit);
        if (auto error = std::get_if<AssetError>(&source))
            return *error;
        const auto& bytes = std::get<std::vector<std::byte>>(source);
        return ParseStringTable(bytes.data(), bytes.size());
    }
    std::variant<SourceInventory, AssetError> StringTableImporter::Inspect(const ImportContext& c) const
    {
        auto source = ReadTable(c);
        if (auto error = std::get_if<AssetError>(&source))
            return *error;
        return SourceInventory {};
    }
    std::variant<ImportResult, AssetError> StringTableImporter::Import(const ImportContext& c) const
    {
        if (!c.SourceID.IsValid() || !c.SourceFile.is_absolute() || !c.StagingDirectory.is_absolute() ||
            !c.Settings.empty())
            return AssetError {AssetErrorCode::InvalidArgument, "Invalid string table import context"};
        auto source = ReadTable(c);
        if (auto error = std::get_if<AssetError>(&source))
            return *error;
        auto ids = AllocateLocalIDs(c.PreviousLocalIDs, {RootObjectKey});
        if (auto error = std::get_if<AssetError>(&ids))
            return *error;
        ImportResult out;
        out.LocalIDs       = std::get<LocalIDMap>(ids);
        const auto local   = out.LocalIDs.at(RootObjectKey);
        auto       encoded = EncodeStringTableProduct(std::get<StringTable>(source));
        if (auto error = std::get_if<AssetError>(&encoded))
            return *error;
        out.Products.push_back({local, AssetType::StringTable, std::to_string(local) + ".kstringsb", {}});
        auto written = WriteProductFile(c.StagingDirectory / out.Products.front().StagedFile,
                                        std::get<std::vector<std::byte>>(encoded));
        if (auto error = std::get_if<AssetError>(&written))
            return *error;
        return out;
    }
} // namespace Kans
