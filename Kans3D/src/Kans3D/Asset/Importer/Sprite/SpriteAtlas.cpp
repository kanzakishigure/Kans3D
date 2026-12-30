#include "kspch.h"
#include "SpriteAtlas.h"
#include <iomanip>
#include <set>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Asset/Product/TextureProduct.h"
#include "Kans3D/Asset/Runtime/TextureBlocks.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Kans3D/Asset/Importer/ImporterRegistry.h"
#include "Kans3D/Asset/Importer/Texture/TextureSource.h"

namespace Kans
{
    namespace fs = std::filesystem;
    std::variant<SpriteAtlasSettings, AssetError> ReadSpriteAtlas(const fs::path& file)
    {
        auto loaded = ReadProductFile(file);
        if (auto* e = std::get_if<AssetError>(&loaded))
            return *e;
        auto& data = std::get<std::vector<std::byte>>(loaded);
        return ParseSpriteAtlas(std::string(reinterpret_cast<const char*>(data.data()), data.size()));
    }
    std::variant<SpriteAtlasSettings, AssetError> ParseSpriteAtlas(const std::string& text)
    {
        try
        {
            const auto          root = YAML::Load(text);
            SpriteAtlasSettings s;
            s.Sources              = root["Sources"].as<std::vector<std::string>>();
            s.Size                 = root["Size"].as<uint32_t>(s.Size);
            s.Padding              = root["Padding"].as<uint32_t>(s.Padding);
            const auto filter      = root["Filter"].as<std::string>("Linear");
            const auto compression = root["Compression"].as<std::string>("None");
            if (filter != "Nearest" && filter != "Linear")
                return AssetError {AssetErrorCode::InvalidData, "Choose Linear or Nearest."};
            if (compression != "BC7" && compression != "None")
                return AssetError {AssetErrorCode::InvalidData, "Choose BC7 or None."};
            s.Filter   = filter == "Nearest" ? TextureFilter::Nearest : TextureFilter::Linear;
            s.Compress = compression == "BC7";
            if (s.Size < 4 || (s.Size & (s.Size - 1)) || s.Size > 16384 || s.Padding >= s.Size / 2)
                return AssetError {AssetErrorCode::InvalidData,
                                   "Use a power of two from 4 to 16384 and leave room for the picture."};
            return s;
        }
        catch (const YAML::Exception& e)
        {
            return AssetError {AssetErrorCode::InvalidData, e.what()};
        }
    }
    std::string WriteSpriteAtlas(const SpriteAtlasSettings& s)
    {
        YAML::Node root;
        root["Sources"]     = s.Sources;
        root["Size"]        = s.Size;
        root["Padding"]     = s.Padding;
        root["Compression"] = s.Compress ? "BC7" : "None";
        root["Filter"]      = s.Filter == TextureFilter::Nearest ? "Nearest" : "Linear";
        return YAML::Dump(root);
    }

    std::variant<ImportInputs, AssetError> SpriteAtlasImporter::DiscoverInputs(const ImportContext& c) const
    {
        auto parsed = ReadSpriteAtlas(c.SourceFile);
        if (auto* e = std::get_if<AssetError>(&parsed))
            return *e;
        auto registry = CreateDefaultImporterRegistry();
        if (auto* e = std::get_if<AssetError>(&registry))
            return *e;
        ImportInputs       found;
        std::set<fs::path> pictures;
        auto               add = [&](const fs::path& path) {
            auto  importer = std::get<ImporterRegistry>(registry).Resolve(path);
            auto* type     = std::get_if<RegisteredImporter>(&importer);
            if (type && type->Name == "TextureImporter")
                pictures.insert(path.lexically_normal());
        };
        try
        {
            for (const auto& name : std::get<SpriteAtlasSettings>(parsed).Sources)
            {
                auto relative = fs::u8path(name);
                auto path     = (c.AssetRoot / relative).lexically_normal();
                auto local    = fs::weakly_canonical(path).lexically_relative(fs::weakly_canonical(c.AssetRoot));
                if (relative.has_root_path() || local.empty() || *local.begin() == "..")
                    return AssetError {AssetErrorCode::InvalidArgument,
                                       "Choose a picture or folder in the project: " + name};
                if (fs::is_directory(path))
                {
                    for (const auto& entry : fs::recursive_directory_iterator(path))
                        if (!entry.is_symlink() && entry.is_regular_file())
                            add(entry.path());
                }
                else if (fs::is_regular_file(path))
                    add(path);
                else
                    found.Warnings.push_back("Missing picture or folder: " + name);
            }
        }
        catch (const fs::filesystem_error& e)
        {
            return AssetError {AssetErrorCode::IoError, e.what()};
        }
        for (const auto& file : pictures)
            DiscoverSpriteMaps(file, found);
        pictures.insert(found.ProductSources.begin(), found.ProductSources.end());
        found.ProductSources.assign(pictures.begin(), pictures.end());
        return found;
    }

    namespace
    {
        uint32_t Aligned(uint32_t n, uint32_t alignment) { return (n + alignment - 1) / alignment * alignment; }
        uint32_t PowerOfTwo(uint32_t n)
        {
            uint32_t p = 1;
            while (p < n)
                p *= 2;
            return p;
        }
        void CopyFrame(TextureData& page, const AtlasFrame& frame, glm::uvec4 cell, uint32_t width)
        {
            const auto& src    = *frame.Picture;
            auto        r      = frame.Region.Rect;
            auto&       pixels = page.Mips.front().Pixels;
            for (uint32_t y = cell.y; y < cell.w; ++y)
            {
                auto sy = r.y + std::clamp(y, cell.y + cell.z, cell.y + cell.z + r.w - 1) - (cell.y + cell.z);
                if (src.Origin == TextureOrigin::BottomLeft)
                    sy = src.Height - 1 - sy;
                const auto* row = src.Mips.front().Pixels.data() + (size_t(sy) * src.Width + r.x) * 4;
                auto*       dst = pixels.data() + (size_t(y) * page.Width + cell.x) * 4;
                for (uint32_t x = 0; x < cell.z; ++x)
                    std::memcpy(dst + x * 4, row, 4);
                std::memcpy(dst + cell.z * 4, row, r.z * 4);
                for (uint32_t x = cell.z + r.z; x < width; ++x)
                    std::memcpy(dst + x * 4, row + (r.z - 1) * 4, 4);
            }
        }
    } // namespace
    std::vector<AtlasPage>
    PackSprites(const SpriteAtlasSettings& s, std::vector<AtlasFrame> frames, std::vector<std::string>& warnings)
    {
        // Keep each padded cell on a whole texel (or BC block) boundary at every stored level.
        uint32_t levels = 0;
        while ((2u << levels) <= s.Padding)
            ++levels;
        uint32_t alignment = (s.Compress ? 4u : 1u) << levels;
        uint32_t pad       = (std::max)(1u, s.Padding);
        struct Shelf
        {
            uint32_t X, Y, Height;
        };
        struct Placement
        {
            size_t   Index;
            uint32_t X, Y;
        };
        struct Bin
        {
            std::vector<Shelf>     Rows;
            std::vector<Placement> Items;
            uint32_t               Width = 0, Height = 0;
            TextureColorSpace      Space;
            TextureAlphaMode       Alpha;
        };
        // A 16384 square RGBA page exceeds the texture product's 512 MiB budget.
        // Split the shelf before growing to that area, retaining support for long strips.
        auto fits = [](uint32_t width, uint32_t height) {
            return uint64_t(PowerOfTwo(width)) * PowerOfTwo(height) <= 8192ull * 8192;
        };
        std::vector<Bin> bins;
        std::stable_sort(frames.begin(), frames.end(), [](const auto& a, const auto& b) {
            return std::tie(a.Region.Rect.w, a.Region.Rect.z) > std::tie(b.Region.Rect.w, b.Region.Rect.z);
        });
        for (size_t i = 0; i < frames.size(); ++i)
        {
            auto&       frame  = frames[i];
            auto        r      = frame.Region.Rect;
            const auto& source = *frame.Picture;
            if (!r.z || !r.w || uint64_t(r.x) + r.z > source.Width || uint64_t(r.y) + r.w > source.Height ||
                uint64_t(r.z) + 2 * pad > s.Size || uint64_t(r.w) + 2 * pad > s.Size ||
                source.Format != TexturePixelFormat::RGBA8)
            {
                warnings.push_back("Cannot pack " + frame.Region.Name + " (" + frame.ID.ToString() + ")");
                continue;
            }
            auto width = Aligned(r.z + 2 * pad, alignment), height = Aligned(r.w + 2 * pad, alignment);
            if (width > s.Size || height > s.Size || !fits(width, height))
            {
                warnings.push_back("No room for " + frame.Region.Name);
                continue;
            }
            for (size_t j = 0;; ++j)
            {
                if (j == bins.size())
                    bins.push_back({{}, {}, 0, 0, source.ColorSpace, source.AlphaMode});
                auto& bin = bins[j];
                if (bin.Space != source.ColorSpace || bin.Alpha != source.AlphaMode)
                    continue;
                auto row = std::find_if(bin.Rows.begin(), bin.Rows.end(), [&](auto& line) {
                    return height <= line.Height && width <= s.Size - line.X &&
                           fits((std::max)(bin.Width, line.X + width), bin.Height);
                });
                if (row == bin.Rows.end())
                {
                    if (bin.Height + height > s.Size || !fits((std::max)(bin.Width, width), bin.Height + height))
                        continue;
                    bin.Rows.push_back({0, bin.Height, height});
                    bin.Height += height;
                    row = std::prev(bin.Rows.end());
                }
                bin.Items.push_back({i, row->X, row->Y});
                row->X += width;
                bin.Width = (std::max)(bin.Width, row->X);
                break;
            }
        }
        std::vector<AtlasPage> pages;
        for (const auto& bin : bins)
        {
            auto& page         = pages.emplace_back();
            auto& texture      = page.Texture;
            texture.Width      = PowerOfTwo(bin.Width);
            texture.Height     = PowerOfTwo(bin.Height);
            texture.Filter     = s.Filter;
            texture.Wrap       = TextureWrap::Clamp;
            texture.ColorSpace = bin.Space;
            texture.AlphaMode  = bin.Alpha;
            texture.Mips.emplace_back().Pixels.resize(size_t(texture.Width) * texture.Height * 4);
            for (auto item : bin.Items)
            {
                auto  frame = frames[item.Index];
                auto& r     = frame.Region.Rect;
                CopyFrame(texture,
                          frame,
                          {item.X, item.Y, pad, item.Y + Aligned(r.w + 2 * pad, alignment)},
                          Aligned(r.z + 2 * pad, alignment));
                for (size_t i = 0; i < 3; ++i)
                {
                    if (!frame.Maps[i])
                        continue;
                    auto& map = page.Maps[i];
                    if (map.Mips.empty())
                    {
                        map.Width  = texture.Width;
                        map.Height = texture.Height;
                        map.Wrap   = texture.Wrap;
                        map.Filter = texture.Filter;
                        map.Usage  = i == 0 ? TextureUsage::Normal : i == 1 ? TextureUsage::Data : TextureUsage::Color;
                        map.ColorSpace = i == 2 ? frame.Maps[i]->ColorSpace : TextureColorSpace::Linear;
                        map.Mips.emplace_back().Pixels.resize(size_t(map.Width) * map.Height * 4);
                    }
                    auto secondary    = frame;
                    secondary.Picture = frame.Maps[i];
                    CopyFrame(map,
                              secondary,
                              {item.X, item.Y, pad, item.Y + Aligned(r.w + 2 * pad, alignment)},
                              Aligned(r.z + 2 * pad, alignment));
                }
                r.x = item.X + pad;
                r.y = item.Y + pad;
                page.Used += uint64_t(r.z) * r.w;
                frame.Picture = nullptr;
                page.Frames.push_back(std::move(frame));
            }
            if (levels)
            {
                auto generated = GenerateTextureMips(texture);
                if (auto* error = std::get_if<AssetError>(&generated))
                {
                    warnings.push_back("Cannot build page for " + page.Frames.front().Region.Name + ": " +
                                       error->Message);
                    pages.pop_back();
                    continue;
                }
                texture = std::get<TextureData>(std::move(generated));
                texture.Mips.resize(levels + 1);
            }
        }
        return pages;
    }
    std::variant<ImportResult, AssetError> SpriteAtlasImporter::Import(const ImportContext& c) const
    {
        auto parsed = ReadSpriteAtlas(c.SourceFile);
        if (auto* e = std::get_if<AssetError>(&parsed))
            return *e;
        const auto&                    s = std::get<SpriteAtlasSettings>(parsed);
        ImportResult                   out;
        std::vector<AtlasFrame>        frames;
        std::map<AssetID, TextureData> images, secondaryImages;
        std::set<fs::path>             companions;
        for (const auto& entry : c.ProductsBySource)
            for (size_t i = 0; i < 3; ++i)
                companions.insert(SpriteMapPath(entry.first, i));
        for (const auto& [file, id] : c.ProductsBySource)
        {
            if (!id.IsValid())
                continue;
            auto key     = id.GetSourceID().ToString();
            auto records = c.Settings.find("frames." + key);
            if (records == c.Settings.end() || records->second.empty())
            {
                if (!companions.count(file))
                    out.Warnings.push_back("No sprites in " + file.filename().u8string());
                continue;
            }
            auto rows = ReadSpriteRecords(records->second);
            if (auto* e = std::get_if<AssetError>(&rows))
                return *e;
            auto bytes = c.ProductBytes.find(id);
            if (bytes == c.ProductBytes.end())
                return AssetError {AssetErrorCode::NotFound, "Missing picture " + file.u8string()};
            auto picture = DecodeTextureProduct(bytes->second.data(), bytes->second.size());
            if (auto* e = std::get_if<AssetError>(&picture))
                return *e;
            auto& image = images[id];
            image       = std::get<TextureData>(std::move(picture));
            if (IsBlockCompressed(image.Format))
            {
                auto decoded = DecodeTextureBlocks(image, 1);
                if (auto* e = std::get_if<AssetError>(&decoded))
                    return *e;
                image = std::get<TextureData>(std::move(decoded));
            }
            std::array<const TextureData*, 3> maps {};
            for (size_t i = 0; i < 3; ++i)
            {
                auto path   = SpriteMapPath(file, i);
                auto source = c.ProductsBySource.find(path);
                if (source == c.ProductsBySource.end() || !source->second.IsValid())
                    continue;
                auto data = c.ProductBytes.find(source->second);
                if (data == c.ProductBytes.end())
                    return AssetError {AssetErrorCode::NotFound, path.u8string()};
                auto decoded = DecodeTextureProduct(data->second.data(), data->second.size());
                if (auto* error = std::get_if<AssetError>(&decoded))
                    return *error;
                auto& map = secondaryImages[source->second];
                map       = std::get<TextureData>(std::move(decoded));
                if (IsBlockCompressed(map.Format))
                {
                    const bool twoChannelNormal = i == 0 && map.Format == TexturePixelFormat::BC5;
                    auto       pixels           = DecodeTextureBlocks(map, 1);
                    if (auto* error = std::get_if<AssetError>(&pixels))
                        return *error;
                    map = std::get<TextureData>(std::move(pixels));
                    if (twoChannelNormal)
                    {
                        // BC5 stores XY only. Mip filtering needs the positive hemisphere, not blue = 0.
                        auto& rgba = map.Mips.front().Pixels;
                        for (size_t j = 0; j < rgba.size(); j += 4)
                        {
                            float x     = float(rgba[j]) / 127.5f - 1;
                            float y     = float(rgba[j + 1]) / 127.5f - 1;
                            float z     = std::sqrt((std::max)(0.f, 1 - x * x - y * y));
                            rgba[j + 2] = std::byte(uint8_t(128 + z * 127));
                        }
                    }
                }
                if (map.Width == image.Width && map.Height == image.Height && map.Format == TexturePixelFormat::RGBA8)
                    maps[i] = &map;
                else
                    out.Warnings.push_back(path.u8string() + " must match the sprite sheet size and format");
            }
            float units = 100;
            if (auto found = c.Settings.find("units." + key); found != c.Settings.end())
            {
                std::istringstream in(found->second);
                in.imbue(std::locale::classic());
                if (!(in >> units) || !(units > 0))
                    return AssetError {AssetErrorCode::InvalidData, "Invalid pixels per unit for " + file.u8string()};
            }
            for (auto& r : std::get<std::vector<SpriteRegion>>(rows))
                if (!r.Removed)
                    frames.push_back({{id.GetSourceID(), r.Local}, r, units, &image, maps});
        }
        auto                     pages    = PackSprites(s, std::move(frames), out.Warnings);
        auto                     pageKey  = [](size_t index) { return "page:" + std::to_string(index); };
        auto                     frameKey = [](AssetID id) { return "frame:" + id.ToString(); };
        std::vector<std::string> keys;
        for (size_t i = 0; i < pages.size(); ++i)
        {
            keys.push_back(pageKey(i));
            for (size_t j = 0; j < 3; ++j)
                if (!pages[i].Maps[j].Mips.empty())
                    keys.push_back(pageKey(i) + SpriteSuffixes[j]);
            for (auto& frame : pages[i].Frames)
                keys.push_back(frameKey(frame.ID));
        }
        auto ids = AllocateLocalIDs(c.PreviousLocalIDs, keys);
        if (auto* e = std::get_if<AssetError>(&ids))
            return *e;
        out.LocalIDs = std::get<LocalIDMap>(std::move(ids));
        for (size_t i = 0; i < pages.size(); ++i)
        {
            auto&                 page  = pages[i];
            const auto            width = page.Texture.Width, height = page.Texture.Height;
            TextureImportSettings settings;
            settings.Compression = s.Compress ? TextureCompression::BC7 : TextureCompression::None;
            auto encoded         = BuildTextureBytes(std::move(page.Texture), settings, 4);
            if (auto* e = std::get_if<AssetError>(&encoded))
                return *e;
            auto local = out.LocalIDs.at(pageKey(i));
            auto name  = std::to_string(local) + "-" + std::to_string(page.Used) + ".ktex";
            auto write = WriteProductFile(c.StagingDirectory / name, std::get<std::vector<std::byte>>(encoded));
            if (auto* e = std::get_if<AssetError>(&write))
                return *e;
            out.Products.push_back({local, AssetType::Texture, name, {}});
            const AssetID pageID {c.SourceID, local};
            std::array<AssetID, 3> secondary {};
            for (size_t j = 0; j < 3; ++j)
            {
                auto& map = page.Maps[j];
                if (map.Mips.empty())
                    continue;
                if (s.Padding > 1)
                {
                    auto chain = GenerateTextureMips(map);
                    if (auto* error = std::get_if<AssetError>(&chain))
                        return *error;
                    map          = std::get<TextureData>(std::move(chain));
                    size_t count = 1;
                    while ((1u << count) <= s.Padding && count < map.Mips.size())
                        ++count;
                    map.Mips.resize(count);
                }
                auto bytes = BuildTextureBytes(std::move(map), settings, 4);
                if (auto* error = std::get_if<AssetError>(&bytes))
                    return *error;
                auto key       = out.LocalIDs.at(pageKey(i) + SpriteSuffixes[j]);
                auto path      = std::to_string(key) + ".ktex";
                auto persisted = WriteProductFile(c.StagingDirectory / path, std::get<std::vector<std::byte>>(bytes));
                if (auto* error = std::get_if<AssetError>(&persisted))
                    return *error;
                out.Products.push_back({key, AssetType::Texture, path, {}});
                secondary[j] = {c.SourceID, key};
            }
            for (auto& frame : page.Frames)
            {
                auto               alias = out.LocalIDs.at(frameKey(frame.ID));
                auto               file  = std::to_string(alias) + ".kframe";
                std::ostringstream stream;
                stream.imbue(std::locale::classic());
                std::vector<AssetID> dependencies {pageID};
                auto                 maps = secondary;
                for (size_t j = 0; j < 3; ++j)
                    if (!frame.Maps[j])
                        maps[j] = {};
                auto header = SpriteMapHeader(maps, dependencies);
                if (dependencies.size() > 1)
                    stream << "KSPR3 " << header;
                dependencies.push_back(frame.ID);
                stream << "KSPR2 " << pageID.ToString() << ' ' << frame.ID.ToString() << ' ' << width << ' ' << height
                       << ' ' << std::setprecision(9) << frame.PixelsPerUnit << ' '
                       << WriteSpriteRecords({frame.Region});
                auto  text = stream.str();
                auto* data = reinterpret_cast<const std::byte*>(text.data());
                auto  saved =
                    WriteProductFile(c.StagingDirectory / file, std::vector<std::byte>(data, data + text.size()));
                if (auto* e = std::get_if<AssetError>(&saved))
                    return *e;
                out.Products.push_back({alias, AssetType::Sprite, file, dependencies});
            }
        }
        return out;
    }
} // namespace Kans
