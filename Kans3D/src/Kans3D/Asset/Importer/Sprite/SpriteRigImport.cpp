#include "kspch.h"
#include "SpriteRigImport.h"
#include <cstring>
#include <iomanip>
#include <set>
#include <yaml-cpp/binary.h>
#include "Kans3D/Animation/AnimationProduct.h"
#include "Kans3D/Animation/SpriteAnimation.h"
#include "Kans3D/Animation/SpriteRig.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"

namespace Kans
{
    namespace
    {
        // Store exact float bits. Adjacent vertices often have identical weights.
        // The corresponding index of the previous pair of triangles is usually one away.
        std::string PackMesh(const SpriteRig& rig)
        {
            std::vector<unsigned char> bytes;
            auto                       word = [&](uint32_t n) {
                for (unsigned i = 0; i < 32; i += 8)
                    bytes.push_back(static_cast<unsigned char>(n >> i));
            };
            auto scalar = [&](float f) {
                uint32_t bits;
                std::memcpy(&bits, &f, sizeof(bits));
                word(bits);
            };
            word(uint32_t(rig.Points.size()));
            MeshSkinVertex previous {};
            for (const auto& point : rig.Points)
            {
                scalar(point.UV.x);
                scalar(point.UV.y);
                const auto& skin   = point.Skin;
                bool        change = skin.Joints != previous.Joints || skin.Weights != previous.Weights;
                bytes.push_back(change);
                if (change)
                {
                    for (auto j : skin.Joints)
                        word(j);
                    for (auto w : skin.Weights)
                        scalar(w);
                    previous = skin;
                }
            }
            for (size_t i = 0; i < rig.Indices.size(); ++i)
            {
                uint32_t d = rig.Indices[i] - (i >= 6 ? rig.Indices[i - 6] : 0);
                while (d >= 128)
                {
                    bytes.push_back(static_cast<unsigned char>(d | 128));
                    d >>= 7;
                }
                bytes.push_back(static_cast<unsigned char>(d));
            }
            return YAML::EncodeBase64(bytes.data(), bytes.size());
        }
        bool UnpackMesh(const std::string& text, SpriteRig& rig)
        {
            auto   bytes = YAML::DecodeBase64(text);
            size_t pos   = 0;
            auto   word  = [&]() {
                uint32_t n = 0;
                for (unsigned i = 0; i < 32; i += 8)
                    n |= uint32_t(bytes[pos++]) << i;
                return n;
            };
            auto scalar = [&]() {
                auto  bits = word();
                float f;
                std::memcpy(&f, &bits, sizeof(f));
                return f;
            };
            if (bytes.size() < 4)
                return false;
            auto           count = word();
            MeshSkinVertex skin {};
            for (uint32_t i = 0; i < count; ++i)
            {
                if (bytes.size() - pos < 9)
                    return false;
                float x = scalar(), y = scalar();
                if (bytes[pos++])
                {
                    if (bytes.size() - pos < 32)
                        return false;
                    for (auto& j : skin.Joints)
                        j = word();
                    for (auto& w : skin.Weights)
                        w = scalar();
                }
                rig.Points.push_back({{x, y}, skin});
            }
            while (pos < bytes.size())
            {
                uint32_t d = 0;
                for (unsigned shift = 0;; shift += 7)
                {
                    if (pos == bytes.size() || (shift == 28 && bytes[pos] >= 16))
                        return false;
                    auto byte = bytes[pos++];
                    d |= uint32_t(byte & 127) << shift;
                    if (!(byte & 128))
                        break;
                }
                auto i = rig.Indices.size();
                rig.Indices.push_back(d + (i >= 6 ? rig.Indices[i - 6] : 0));
            }
            return true;
        }
    } // namespace
    void WriteSpriteRig(std::ostream& out, const SpriteRig& rig)
    {
        out << " R2 " << rig.SkeletonLocal << ' ' << std::quoted(rig.Category) << ' ' << rig.Order << ' '
            << rig.Origin.x << ' ' << rig.Origin.y << ' ' << rig.Size.x << ' ' << rig.Size.y;
        out << ' ' << rig.Bones.size();
        for (const auto& b : rig.Bones)
            out << ' ' << std::quoted(b.Name) << ' ' << b.Parent << ' ' << b.Start.x << ' ' << b.Start.y << ' '
                << b.End.x << ' ' << b.End.y << ' ' << b.Order;
        out << ' ' << PackMesh(rig);
        out << ' ' << rig.Shapes.size();
        for (const auto& [name, deltas] : rig.Shapes)
        {
            out << ' ' << std::quoted(name) << ' ' << deltas.size();
            for (auto [index, d] : deltas)
                out << ' ' << index << ' ' << d.x << ' ' << d.y;
        }
    }
    bool ReadSpriteRig(std::istream& in, SpriteRegion& region)
    {
        auto        rig   = CreateRef<SpriteRig>();
        size_t      count = 0;
        std::string version;
        if (!(in >> version >> rig->SkeletonLocal >> std::quoted(rig->Category) >> rig->Order >> rig->Origin.x >>
              rig->Origin.y >> rig->Size.x >> rig->Size.y >> count) ||
            (version != "R1" && version != "R2") || count > 65536)
            return false;
        // Consume before allocating the next element, even for corrupt counts.
        for (size_t i = 0; i < count; ++i)
        {
            SpriteBone b;
            if (!(in >> std::quoted(b.Name) >> b.Parent >> b.Start.x >> b.Start.y >> b.End.x >> b.End.y >> b.Order))
                return false;
            rig->Bones.push_back(std::move(b));
        }
        if (version == "R2")
        {
            std::string data;
            if (!(in >> data) || !UnpackMesh(data, *rig))
                return false;
        }
        else
        {
            if (!(in >> count))
                return false;
            for (size_t i = 0; i < count; ++i)
            {
                SpritePoint p;
                if (!(in >> p.UV.x >> p.UV.y))
                    return false;
                for (int k = 0; k < 4; ++k)
                    if (!(in >> p.Skin.Joints[k] >> p.Skin.Weights[k]))
                        return false;
                rig->Points.push_back(p);
            }
            if (!(in >> count))
                return false;
            for (size_t i = 0; i < count; ++i)
            {
                uint32_t index;
                if (!(in >> index))
                    return false;
                rig->Indices.push_back(index);
            }
        }
        if (!(in >> count))
            return false;
        for (size_t i = 0; i < count; ++i)
        {
            std::string name;
            size_t      n;
            if (!(in >> std::quoted(name) >> n) || rig->Shapes.count(name))
                return false;
            auto& shape = rig->Shapes[name];
            for (size_t j = 0; j < n; ++j)
            {
                uint32_t  index;
                glm::vec2 d;
                if (!(in >> index >> d.x >> d.y) || !shape.emplace(index, d).second)
                    return false;
            }
        }
        if (!rig->Valid())
            return false;
        region.Rig = std::move(rig);
        return true;
    }

    std::optional<AssetError>
    ImportSpriteRig(const ImportContext& context, std::vector<SpriteRegion>& records, ImportResult& result)
    {
        const SpriteRig*                                        source = nullptr;
        std::map<std::string, std::vector<const SpriteRegion*>> categories;
        std::set<std::string>                                   shapes;
        for (const auto& row : records)
        {
            if (!row.Rig)
                continue;
            if (row.Removed)
            {
                result.Warnings.push_back("Missing cut for " + row.Name +
                                          ". Its bones and weights are stored with the removed frame.");
                continue;
            }
            const auto& rig = *row.Rig;
            if (!source)
                source = &rig;
            if (source->Bones.size() != rig.Bones.size() ||
                !std::equal(source->Bones.begin(),
                            source->Bones.end(),
                            rig.Bones.begin(),
                            [](const SpriteBone& a, const SpriteBone& b) {
                                return a.Name == b.Name && a.Parent == b.Parent && a.Start == b.Start && a.End == b.End;
                            }))
                return AssetError {AssetErrorCode::InvalidData, "Different skeleton on " + row.Name};
            for (const auto& item : rig.Shapes)
                shapes.insert(item.first);
            if (!rig.Category.empty())
                categories[rig.Category].push_back(&row);
        }
        if (!source)
            return {};
        std::vector<std::string> keys {SpriteSkeletonKey};
        for (const auto& item : categories)
            keys.push_back(SpriteCategoryKey(item.first));
        auto ids = AllocateLocalIDs(result.LocalIDs, keys);
        if (auto error = std::get_if<AssetError>(&ids))
            return *error;
        result.LocalIDs = std::get<LocalIDMap>(std::move(ids));
        auto skeleton   = source->Skeleton();
        skeleton.ShapeKeys.clear();
        for (const auto& name : shapes)
            skeleton.ShapeKeys.push_back({name});
        auto encoded = EncodeSkeletonProduct(skeleton);
        if (auto error = std::get_if<AssetError>(&encoded))
            return *error;
        auto local = result.LocalIDs.at(SpriteSkeletonKey);
        for (auto& row : records)
            if (row.Rig && row.Rig->SkeletonLocal != local)
            {
                auto copy           = CreateRef<SpriteRig>(*row.Rig);
                copy->SkeletonLocal = local;
                row.Rig             = std::move(copy);
            }
        auto file  = std::to_string(local) + ".kskeleton";
        auto saved = WriteProductFile(context.StagingDirectory / file, std::get<std::vector<std::byte>>(encoded));
        if (auto error = std::get_if<AssetError>(&saved))
            return *error;
        result.Products.push_back({local, AssetType::Skeleton, file, {}});
        for (const auto& [category, parts] : categories)
        {
            SpriteAnimation library;
            local = result.LocalIDs.at(SpriteCategoryKey(category));
            file  = std::to_string(local) + ".ksanim";
            ProductDescriptor product {local, AssetType::SpriteAnimation, file, {}};
            for (auto part : parts)
            {
                AssetID sprite(context.SourceID, part->Local);
                product.Dependencies.push_back(sprite);
                library.Animations.push_back({part->Name, 1, SpriteLoop::Once, {{sprite, 1, {}}}});
            }
            auto text = library.Encode();
            auto data = reinterpret_cast<const std::byte*>(text.data());
            auto written =
                WriteProductFile(context.StagingDirectory / file, std::vector<std::byte>(data, data + text.size()));
            if (auto error = std::get_if<AssetError>(&written))
                return *error;
            result.Products.push_back(std::move(product));
        }
        return {};
    }
} // namespace Kans
