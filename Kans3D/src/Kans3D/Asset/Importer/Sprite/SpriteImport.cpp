#include "kspch.h"
#include "SpriteImport.h"
#include <iomanip>
#include <set>
#include <sstream>
#include "Kans3D/Animation/SpriteRig.h"
#include "Kans3D/Asset/Loader/Loader.h"
#include "Kans3D/Asset/Product/TextureProduct.h"
#include "Kans3D/Asset/Runtime/TextureBlocks.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Kans3D/Renderer/Resource/MeshKey.h"
#include "SpriteRigImport.h"

namespace Kans
{
    std::filesystem::path SpriteMapPath(const std::filesystem::path& file, size_t index)
    {
        auto stem = file.stem();
        stem += SpriteSuffixes[index];
        stem += file.extension();
        return file.parent_path() / stem;
    }
    void DiscoverSpriteMaps(const std::filesystem::path& file, ImportInputs& inputs)
    {
        for (size_t i = 0; i < 3; ++i)
        {
            auto            path = SpriteMapPath(file, i);
            std::error_code ec;
            if (!std::filesystem::is_regular_file(path, ec))
            {
                if (ec && ec != std::errc::no_such_file_or_directory)
                    inputs.Warnings.push_back(path.u8string() + " " + ec.message());
                continue;
            }
            inputs.ProductSources.push_back(path);
            inputs.OptionalProductSources.insert(path);
            inputs.ProductSourceSettings[path]["usage"] = i == 0 ? "normal" : i == 1 ? "data" : "color";
        }
    }
    std::string SpriteMapHeader(const std::array<AssetID, 3>& maps, std::vector<AssetID>& dependencies)
    {
        std::string header;
        for (auto id : maps)
        {
            header += (id.IsValid() ? id.ToString() : "-") + " ";
            if (id.IsValid())
                dependencies.push_back(id);
        }
        return header;
    }
    using Box = glm::uvec4;
    bool SpritePixelVisible(const TextureData& picture, size_t i)
    {
        const auto&    pixels = picture.Mips.front().Pixels;
        const uint32_t width = picture.Width, height = picture.Height;
        if (picture.AlphaMode == TextureAlphaMode::Opaque)
            return true;
        if (picture.Origin == TextureOrigin::BottomLeft)
            i = (height - 1 - i / width) * width + i % width;
        if (picture.Format == TexturePixelFormat::RGBA8)
            return pixels[i * 4 + 3] != std::byte {};
        if (picture.Format == TexturePixelFormat::RGBA32Float)
        {
            float alpha;
            std::memcpy(&alpha, pixels.data() + i * 16 + 12, 4);
            return alpha > 0;
        }
        if (picture.Format == TexturePixelFormat::RGBA16Float)
            return pixels[i * 8 + 6] != std::byte {} || (pixels[i * 8 + 7] & std::byte {127}) != std::byte {};
        return true;
    }

    std::vector<Box> CutSprites(const TextureData& picture, const SpriteSettings& settings)
    {
        const uint32_t width = picture.Width, height = picture.Height;
        if (settings.Mode == SpriteMode::None)
            return {};
        if (settings.Mode == SpriteMode::One)
            return {{0, 0, width, height}};
        std::vector<Box> boxes;
        if (settings.Cut == SpriteCut::Manual)
            return {};
        auto visible = [&](size_t i) { return SpritePixelVisible(picture, i); };
        if (settings.Cut == SpriteCut::Automatic)
        {
            std::vector<bool>   visited(size_t(width) * height);
            std::vector<size_t> stack;
            auto                visit = [&](size_t i) {
                if (!visited[i] && visible(i))
                    stack.push_back(i);
                visited[i] = true;
            };
            for (size_t i = 0; i < visited.size(); ++i)
            {
                visit(i);
                if (stack.empty())
                    continue;
                uint32_t left = width, top = height, right = 0, bottom = 0;
                while (!stack.empty())
                {
                    size_t pos = stack.back();
                    stack.pop_back();
                    uint32_t x = uint32_t(pos % width), y = uint32_t(pos / width);
                    left   = std::min(left, x);
                    top    = std::min(top, y);
                    right  = std::max(right, x);
                    bottom = std::max(bottom, y);
                    if (x)
                        visit(pos - 1);
                    if (x + 1 < width)
                        visit(pos + 1);
                    if (y)
                        visit(pos - width);
                    if (y + 1 < height)
                        visit(pos + width);
                }
                boxes.emplace_back(left, top, right - left + 1, bottom - top + 1);
            }
            return boxes;
        }
        auto cell = [&](uint32_t length, uint32_t offset, uint32_t spacing, uint32_t count, uint32_t size) {
            if (settings.Cut == SpriteCut::Cell)
                return size;
            uint64_t gaps = offset + uint64_t(spacing) * (count - 1);
            return gaps >= length ? 0u : uint32_t((length - gaps) / count);
        };
        uint32_t w = cell(width, settings.OffsetX, settings.SpacingX, settings.Columns, settings.Width);
        uint32_t h = cell(height, settings.OffsetY, settings.SpacingY, settings.Rows, settings.Height);
        if (!w || !h)
            return {};
        bool counted = settings.Cut == SpriteCut::Count;
        for (uint64_t y = settings.OffsetY, row = 0; y + h <= height && (!counted || row < settings.Rows);
             y += uint64_t(h) + settings.SpacingY, ++row)
            for (uint64_t x = settings.OffsetX, column = 0; x + w <= width && (!counted || column < settings.Columns);
                 x += uint64_t(w) + settings.SpacingX, ++column)
            {
                bool filled = false;
                for (size_t j = y; !filled && j < y + h; ++j)
                    for (size_t k = x; k < x + w; ++k)
                        if (visible(j * width + k))
                        {
                            filled = true;
                            break;
                        }
                if (filled)
                    boxes.emplace_back(uint32_t(x), uint32_t(y), w, h);
            }
        return boxes;
    }

    std::string WriteSpriteRecords(const std::vector<SpriteRegion>& records)
    {
        std::ostringstream out;
        out.imbue(std::locale::classic());
        out << std::setprecision(9);
        for (const auto& r : records)
        {
            out << r.Local << ' ' << r.Removed << ' ' << r.Rect.x << ' ' << r.Rect.y << ' ' << r.Rect.z << ' '
                << r.Rect.w << ' ' << r.Pivot.x << ' ' << r.Pivot.y << ' ' << r.Border.x << ' ' << r.Border.y << ' '
                << r.Border.z << ' ' << r.Border.w << ' ' << r.Cut.x << ' ' << r.Cut.y << ' ' << r.Cut.z << ' '
                << r.Cut.w << ' ' << std::quoted(r.Name);
            if (r.Rig)
                WriteSpriteRig(out, *r.Rig);
            out << '\n';
        }
        return out.str();
    }

    std::variant<std::vector<SpriteRegion>, AssetError> ReadSpriteRecords(const std::string& text)
    {
        std::istringstream in(text);
        in.imbue(std::locale::classic());
        std::vector<SpriteRegion> records;
        std::set<uint64_t>        ids;
        std::set<std::string>     names;
        while (in >> std::ws && !in.eof())
        {
            auto& r = records.emplace_back();
            if (!(in >> r.Local >> r.Removed >> r.Rect.x >> r.Rect.y >> r.Rect.z >> r.Rect.w >> r.Pivot.x >>
                  r.Pivot.y >> r.Border.x >> r.Border.y >> r.Border.z >> r.Border.w >> r.Cut.x >> r.Cut.y >> r.Cut.z >>
                  r.Cut.w >> std::quoted(r.Name)) ||
                !r.Local || !ids.insert(r.Local).second || !r.Rect.z || !r.Rect.w || r.Name.empty() ||
                (!r.Removed && !names.insert(r.Name).second))
                return AssetError {AssetErrorCode::InvalidData, "Invalid or duplicate sprite record: " + r.Name};
            in >> std::ws;
            if (!in.eof() && in.peek() == 'R' && !ReadSpriteRig(in, r))
                return AssetError {AssetErrorCode::InvalidData, "Invalid sprite bones or mesh on " + r.Name};
        }
        return records;
    }

    namespace
    {
        uint64_t Overlap(Box a, Box b)
        {
            auto length = [](uint64_t x, uint64_t w, uint64_t y, uint64_t h) {
                auto begin = std::max(x, y), end = std::min(x + w, y + h);
                return end > begin ? end - begin : 0;
            };
            return length(a.x, a.z, b.x, b.z) * length(a.y, a.w, b.y, b.w);
        }
        std::string SpriteKey(uint64_t id) { return "sprite:" + std::to_string(id); }
    } // namespace
    std::optional<AssetError>
    MatchSpriteFrames(std::vector<SpriteRegion>& records, const std::vector<Box>& boxes, LocalIDMap& ids)
    {
        std::map<std::array<uint32_t, 4>, size_t> places;
        std::set<std::string>                     names;
        uint64_t                                  last = 0;
        for (auto& entry : ids)
            last = std::max(last, entry.second);
        for (size_t i = 0; i < records.size(); ++i)
        {
            auto& r  = records[i];
            auto  it = ids.find(SpriteKey(r.Local));
            if (it == ids.end() || it->second != r.Local)
                return AssetError {AssetErrorCode::InvalidData, "Unknown sprite identity: " + r.Name};
            names.insert(r.Name);
            if (!r.Removed)
            {
                if (r.Cut.z)
                    r.Rect = r.Cut;
                auto b = r.Rect;
                places.emplace(std::array<uint32_t, 4> {b.x, b.y, b.z, b.w}, i);
                r.Removed = true;
            }
        }
        std::vector<Box> remaining;
        for (auto b : boxes)
        {
            auto it = places.find({b.x, b.y, b.z, b.w});
            if (it == places.end())
                remaining.push_back(b);
            else
            {
                records[it->second].Removed = false;
                places.erase(it);
            }
        }
        // Reserve cells that stayed at their origin even when a grid changed size,
        // before any neighbouring cell can claim them by overlap.
        auto unmatched = remaining.begin();
        for (Box b : remaining)
        {
            auto it = places.lower_bound({b.x, b.y, 0, 0});
            if (it == places.end() || it->first[0] != b.x || it->first[1] != b.y)
            {
                *unmatched++ = b;
                continue;
            }
            auto& region   = records[it->second];
            if (!ResizeSpriteCut(region, b))
                return AssetError {AssetErrorCode::InvalidData, "Cut misses the mesh on " + region.Name};
            region.Removed = false;
            places.erase(it);
        }
        remaining.erase(unmatched, remaining.end());
        // Resolve contested matches by area across the sheet. Ties retain scan order.
        struct Match
        {
            uint64_t Area;
            size_t   BoxIndex, RecordIndex;
        };
        std::vector<Match> matches;
        for (size_t i = 0; i < remaining.size(); ++i)
            for (const auto& place : places)
                if (auto area = Overlap(remaining[i], records[place.second].Rect))
                    matches.push_back({area, i, place.second});
        std::stable_sort(
            matches.begin(), matches.end(), [](const Match& a, const Match& b) { return a.Area > b.Area; });
        for (const auto& match : matches)
        {
            auto& box    = remaining[match.BoxIndex];
            auto& record = records[match.RecordIndex];
            if (box.z && record.Removed)
            {
                if (!ResizeSpriteCut(record, box))
                    return AssetError {AssetErrorCode::InvalidData, "Cut misses the mesh on " + record.Name};
                record.Removed = false;
                box.z          = 0;
            }
        }
        // After exact and overlapping matches, a uniquely sized cut can be
        // moved to free space without losing its rig. Never guess between twins.
        using Extent = std::pair<uint32_t, uint32_t>;
        std::map<Extent, std::vector<size_t>> moved;
        for (const auto& place : places)
        {
            auto& row = records[place.second];
            if (row.Removed && row.Rig)
                moved[{row.Rect.z, row.Rect.w}].push_back(place.second);
        }
        if (!moved.empty())
        {
            std::map<Extent, size_t> counts;
            for (auto b : remaining)
                if (b.z)
                    ++counts[{b.z, b.w}];
            for (auto& b : remaining)
            {
                Extent key {b.z, b.w};
                auto   found = moved.find(key);
                if (!b.z || found == moved.end() || found->second.size() != 1 || counts.at(key) != 1)
                    continue;
                auto& row   = records[found->second.front()];
                row.Rect    = b;
                row.Removed = false;
                b.z         = 0;
            }
        }
        size_t number = 0;
        for (auto b : remaining)
        {
            if (b.z)
            {
                if (last == UINT64_MAX)
                    return AssetError {AssetErrorCode::InvalidData, "Sprite IDs exhausted"};
                auto& r = records.emplace_back();
                r.Local = ++last;
                r.Rect  = b;
                do
                {
                    r.Name = "sprite_" + std::to_string(number++);
                } while (!names.insert(r.Name).second);
                ids.emplace(SpriteKey(last), last);
            }
        }
        return {};
    }
    std::variant<std::monostate, AssetError> ImportSprites(const ImportContext&  context,
                                                           const TextureData&    picture,
                                                           const SpriteSettings& settings,
                                                           ImportResult&         result)
    {
        if (settings.Mode != SpriteMode::None && picture.Kind != TextureKind::Texture2D)
            return AssetError {AssetErrorCode::InvalidArgument, "Choose a 2D picture for sprites"};
        if (settings.Mode == SpriteMode::Several && IsBlockCompressed(picture.Format))
        {
            auto decoded = DecodeTextureBlocks(picture, 1);
            if (auto* error = std::get_if<AssetError>(&decoded))
                return *error;
            return ImportSprites(context, std::get<TextureData>(decoded), settings, result);
        }
        auto parsed = ReadSpriteRecords(context.SpriteRecords);
        if (auto* error = std::get_if<AssetError>(&parsed))
            return *error;
        auto&      records = std::get<std::vector<SpriteRegion>>(parsed);
        const bool manual  = settings.Mode == SpriteMode::Several && settings.Cut == SpriteCut::Manual;
        if (manual)
        {
            std::map<uint64_t, size_t> indices;
            std::set<uint64_t>         allocated;
            for (const auto& entry : result.LocalIDs)
                allocated.insert(entry.second);
            for (auto& row : records)
            {
                indices.emplace(row.Local, size_t(&row - records.data()));
            }
            for (const auto& [key, value] : context.Settings)
            {
                if (key.rfind("sprite_edit.", 0) || value.empty())
                    continue;
                auto  parsedEdit = ReadSpriteRecords(value);
                auto* edits      = std::get_if<std::vector<SpriteRegion>>(&parsedEdit);
                if (!edits || edits->size() != 1 || key != "sprite_edit." + std::to_string(edits->front().Local))
                    return AssetError {AssetErrorCode::InvalidData, "Invalid frame: " + key};
                auto& edit  = edits->front();
                auto  found = indices.find(edit.Local);
                if (found != indices.end())
                {
                    auto& current = records[found->second];
                    if (!edit.Rig)
                        edit.Rig = current.Rig;
                    current = edit;
                }
                else
                {
                    if (!allocated.insert(edit.Local).second)
                        return AssetError {AssetErrorCode::DuplicateID, "Frame ID already in use: " + edit.Name};
                    result.LocalIDs.emplace(SpriteKey(edit.Local), edit.Local);
                    records.push_back(edit);
                }
            }
        }
        else if (auto error = MatchSpriteFrames(records, CutSprites(picture, settings), result.LocalIDs))
            return *error;
        std::set<std::string> active;
        for (auto& region : records)
        {
            if (region.Removed)
                continue;
            region.Cut = {};
            auto found = context.Settings.find("sprite_edit." + std::to_string(region.Local));
            if (!manual && found != context.Settings.end() && !found->second.empty())
            {
                auto  edits = ReadSpriteRecords(found->second);
                auto* rows  = std::get_if<std::vector<SpriteRegion>>(&edits);
                if (!rows || rows->size() != 1 || rows->front().Local != region.Local)
                    return AssetError {AssetErrorCode::InvalidData, "Invalid sprite settings for " + region.Name};
                const auto& edit = rows->front();
                region.Name      = edit.Name;
                region.Pivot     = edit.Pivot;
                region.Border    = edit.Border;
                if (edit.Rig)
                    region.Rig = edit.Rig;
                if (settings.Mode == SpriteMode::Several && edit.Cut.z)
                {
                    region.Cut  = region.Rect;
                    region.Rect = edit.Rect;
                }
            }
            auto b = region.Rect;
            if (uint64_t(b.x) + b.z > picture.Width || uint64_t(b.y) + b.w > picture.Height)
                return AssetError {AssetErrorCode::InvalidArgument, "Sprite outside picture: " + region.Name};
            if (!active.insert(region.Name).second)
                return AssetError {AssetErrorCode::DuplicateID, "Duplicate sprite name: " + region.Name};
        }
        if (auto error = ImportSpriteRig(context, records, result))
            return *error;
        result.SpriteRecords = WriteSpriteRecords(records);
        auto texture         = result.LocalIDs.at("texture:root");
        std::array<AssetID, 3> maps {};
        for (size_t i = 0; i < 3; ++i)
        {
            auto path  = SpriteMapPath(context.SourceFile, i);
            auto found = context.ProductsBySource.find(path);
            if (found == context.ProductsBySource.end() || !found->second.IsValid())
                continue;
            auto bytes = context.ProductBytes.find(found->second);
            if (bytes == context.ProductBytes.end())
                return AssetError {AssetErrorCode::NotFound, path.u8string()};
            auto decoded = DecodeTextureProduct(bytes->second.data(), bytes->second.size());
            if (auto* error = std::get_if<AssetError>(&decoded))
                return *error;
            auto& map = std::get<TextureData>(decoded);
            if (map.Width != picture.Width || map.Height != picture.Height || map.Kind != TextureKind::Texture2D)
                result.Warnings.push_back(path.u8string() + " must match the sprite sheet size");
            else
                maps[i] = found->second;
        }
        std::vector<AssetID> dependencies {AssetID(context.SourceID, texture)};
        auto                 header = SpriteMapHeader(maps, dependencies);
        for (const auto& r : records)
        {
            if (r.Removed)
                continue;
            auto               file = std::to_string(r.Local) + ".ksprite";
            std::ostringstream out;
            out.imbue(std::locale::classic());
            if (dependencies.size() > 1)
                out << "KSPR3 " << header;
            out << "KSPR1 " << texture << ' ' << picture.Width << ' ' << picture.Height << ' ' << std::setprecision(9)
                << settings.PixelsPerUnit << ' ' << WriteSpriteRecords({r});
            auto text = out.str();
            auto data = reinterpret_cast<const std::byte*>(text.data());
            auto written =
                WriteProductFile(context.StagingDirectory / file, std::vector<std::byte>(data, data + text.size()));
            if (auto* error = std::get_if<AssetError>(&written))
                return *error;
            result.Products.push_back({r.Local, AssetType::Sprite, file, dependencies});
        }
        return std::monostate {};
    }

    std::variant<Ref<SpriteAsset>, AssetError> Loader<SpriteAsset>::Load(const AssetLoadContext& context) const
    {
        AssetError bad {AssetErrorCode::InvalidData, "Invalid sprite product " + context.ID.ToString()};
        if (!context.ID.IsValid() || context.Type != AssetType::Sprite || !context.Data || !context.Size)
            return bad;
        std::istringstream in(std::string(reinterpret_cast<const char*>(context.Data), context.Size));
        in.imbue(std::locale::classic());
        auto        asset = CreateRef<SpriteAsset>();
        std::string tag;
        auto&       size    = asset->Picture;
        auto        logical = context.ID;
        in >> tag;
        if (tag == "KSPR3")
        {
            for (auto& map : asset->Maps)
            {
                if (!(in >> tag))
                    return bad;
                if (tag != "-")
                {
                    map = AssetID::FromString(tag);
                    if (!map.IsValid())
                        return bad;
                }
            }
            in >> tag;
        }
        if (tag == "KSPR2")
        {
            std::string page, original;
            in >> page >> original;
            asset->Texture = AssetID::FromString(page);
            logical        = AssetID::FromString(original);
            if (!logical.IsValid() ||
                (logical != context.ID && context.ID.GetSourceID() != asset->Texture.GetSourceID()))
                return bad;
        }
        else if (tag == "KSPR1")
        {
            uint64_t texture = 0;
            in >> texture;
            asset->Texture = AssetID(context.ID.GetSourceID(), texture);
        }
        else
            return bad;
        if (!(in >> size.x >> size.y >> asset->PixelsPerUnit) || !asset->Texture.IsValid() || asset->PixelsPerUnit <= 0)
            return bad;
        auto  parsed  = ReadSpriteRecords(std::string(std::istreambuf_iterator<char>(in), {}));
        auto* records = std::get_if<std::vector<SpriteRegion>>(&parsed);
        if (!records || records->size() != 1)
            return bad;
        auto& r = records->front();
        if (r.Removed || r.Local != logical.GetLocalID() || uint64_t(r.Rect.x) + r.Rect.z > size.x ||
            uint64_t(r.Rect.y) + r.Rect.w > size.y)
            return bad;
        if (r.Rig)
            asset->Geometry = CreateRef<RuntimeMesh>(r.Rig->Geometry({logical.GetSourceID(), r.Rig->SkeletonLocal}));
        asset->Region  = std::move(r);
        asset->assetID = context.ID;
        return asset;
    }
} // namespace Kans
