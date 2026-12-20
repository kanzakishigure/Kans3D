#pragma once
#include <algorithm>
#include <cmath>
#include <cstring>
#include <istream>
#include <stdexcept>
#include "Kans3D/Renderer/Resource/MeshKey.h"
#include "GeometryCacheComponent.h"
namespace Kans
{
    struct PointCacheOptions
    {
        float Scale = 1, FPS = 30;
        int   First = 0, Last = -1;
        bool  ZUp = true, Quantize = true;
    };

    // Resident packed payload. The topology is captured once from the companion mesh.
    // PC2 has no vertex IDs, so equal-count reordering at export cannot be detected.
    struct GeometryCache final : Asset
    {
        static AssetType GetStaticType() { return AssetType::GeometryCache; }
        AssetType        GetAssetType() const override { return GetStaticType(); }
        // KGC1 is little-endian. Its fixed header and index table precede the
        // frame array so that frame offsets do not depend on any other frame.
        std::vector<std::byte> Encode() const
        {
            std::vector<std::byte> result;
            auto                   append = [&](const void* p, size_t bytes) {
                auto ptr = static_cast<const std::byte*>(p);
                if (bytes)
                    result.insert(result.end(), ptr, ptr + bytes);
            };
            append("KGC1", 4);
            append(&Count, 4);
            append(&FPS, 8);
            uint32_t flags = uint32_t(Quantized) | (uint32_t(HasNormals) << 1), indexCount = uint32_t(Indices.size());
            append(&flags, 4);
            append(&indexCount, 4);
            append(Indices.data(), Indices.size() * 4);
            append(Bytes.data(), Bytes.size());
            return result;
        }
        static Ref<GeometryCache> Read(const void* data, size_t size)
        {
            if (!data || size < 24 || std::memcmp(data, "KGC1", 4))
                throw std::runtime_error("Invalid geometry cache header");
            auto     p   = CreateRef<GeometryCache>();
            auto     src = static_cast<const unsigned char*>(data);
            uint32_t flags, indexCount;
            std::memcpy(&p->Count, src + 4, 4);
            std::memcpy(&p->FPS, src + 8, 8);
            std::memcpy(&flags, src + 16, 4);
            std::memcpy(&indexCount, src + 20, 4);
            p->Quantized  = (flags & 1) != 0;
            p->HasNormals = (flags & 2) != 0;
            size_t offset = 24ull + 4ull * indexCount;
            if (!p->Count || flags > 3 || !std::isfinite(p->FPS) || p->FPS <= 0 || indexCount % 3 || offset >= size ||
                (size - offset) % p->Stride())
                throw std::runtime_error("Invalid geometry cache layout");
            p->Indices.resize(indexCount);
            if (indexCount)
                std::memcpy(p->Indices.data(), src + 24, indexCount * 4ull);
            for (auto index : p->Indices)
                if (index >= p->Count)
                    throw std::runtime_error("Invalid geometry cache index");
            p->Bytes.assign(src + offset, src + size);
            for (size_t frame = 0; frame < p->Frames(); ++frame)
            {
                auto block = p->Bytes.data() + frame * p->Stride();
                for (size_t j = 0; j < (p->Quantized ? 24 : 24 + 12ull * p->Count); j += 4)
                {
                    float v;
                    std::memcpy(&v, block + j, 4);
                    if (!std::isfinite(v) || std::abs(v) > 1e30f)
                        throw std::runtime_error("Invalid geometry cache sample");
                }
            }
            return p;
        }
        uint32_t                   Count     = 0;
        double                     FPS       = 30;
        bool                       Quantized = true, HasNormals = false;
        std::vector<uint32_t>      Indices;
        std::vector<unsigned char> Bytes;
        size_t Stride() const { return 24ull + size_t(Count) * ((Quantized ? 6 : 12) + (HasNormals ? 3 : 0)); }
        size_t Frames() const { return Bytes.size() / Stride(); }
        bool   Matches(const MeshData& mesh) const
        {
            return Count == mesh.Vertices.size() && mesh.Sections.size() == 1 && Indices == mesh.Indices;
        }
        void Append(const std::vector<glm::vec3>& points, const std::vector<glm::vec3>& normals = {})
        {
            if (!Count || points.size() != Count || normals.size() != (HasNormals ? Count : 0))
                throw std::runtime_error("Variable topology is unsupported");
            glm::vec3 lo = points.front(), hi = lo;
            for (auto p : points)
            {
                for (int k = 0; k < 3; ++k)
                    if (!std::isfinite(p[k]) || std::abs(p[k]) > 1e30f)
                        throw std::runtime_error("Invalid cache position");
                lo = glm::min(lo, p);
                hi = glm::max(hi, p);
            }
            for (auto n : normals)
                for (int k = 0; k < 3; ++k)
                    if (!std::isfinite(n[k]))
                        throw std::runtime_error("Invalid cache normal");
            const auto step   = (hi - lo) / 65535.f;
            const auto offset = Bytes.size();
            Bytes.resize(offset + Stride());
            auto* dst   = Bytes.data() + offset;
            auto  write = [&](auto x) {
                std::memcpy(dst, &x, sizeof(x));
                dst += sizeof(x);
            };
            for (int k = 0; k < 3; ++k)
                write(lo[k]);
            for (int k = 0; k < 3; ++k)
                write(step[k]);
            for (auto p : points)
                for (int k = 0; k < 3; ++k)
                    if (Quantized)
                        write(
                            uint16_t(step[k] > 0 ? std::clamp(std::round((p[k] - lo[k]) / step[k]), 0.f, 65535.f) : 0));
                    else
                        write(p[k]);
            for (auto n : normals)
                for (int k = 0; k < 3; ++k)
                    write(int8_t(std::round(std::clamp(n[k], -1.f, 1.f) * 127.f)));
        }
        void Decode(size_t frame, std::vector<glm::vec3>& out, std::vector<glm::vec3>* normals = nullptr) const
        {
            if (frame >= Frames())
                throw std::out_of_range("Geometry cache frame");
            const auto* src = Bytes.data() + Stride() * frame;
            float       header[6];
            std::memcpy(header, src, 24);
            src += 24;
            out.resize(Count);
            for (auto& p : out)
                for (int k = 0; k < 3; ++k)
                    if (Quantized)
                    {
                        uint16_t code;
                        std::memcpy(&code, src, 2);
                        src += 2;
                        p[k] = header[k] + header[k + 3] * code;
                    }
                    else
                    {
                        std::memcpy(&p[k], src, 4);
                        src += 4;
                    }
            if (normals)
            {
                normals->resize(HasNormals ? Count : 0);
                for (auto& n : *normals)
                    for (int k = 0; k < 3; ++k)
                        n[k] = float(int8_t(*src++)) / 127.f;
            }
        }
        static Ref<GeometryCache> Import(std::istream& file, const MeshData& mesh, PointCacheOptions opt = {})
        {
            char    magic[12];
            int32_t version, count, frames;
            float   start, spacing;
            auto    read = [&](auto& x) {
                if (!file.read(reinterpret_cast<char*>(&x), sizeof(x)))
                    throw std::runtime_error("Truncated PC2 data");
            };
            read(magic);
            read(version);
            read(count);
            read(start);
            read(spacing);
            read(frames);
            if (std::memcmp(magic, "POINTCACHE2", 12) || version != 1 || count <= 0 || frames <= 0 || !(spacing > 0) ||
                !std::isfinite(spacing) || !(opt.FPS > 0) || !std::isfinite(opt.FPS) || !std::isfinite(opt.Scale))
                throw std::runtime_error("Invalid PC2 header or settings");
            auto cache       = CreateRef<GeometryCache>();
            cache->Count     = count;
            cache->FPS       = double(opt.FPS) / spacing;
            cache->Indices   = mesh.Indices;
            cache->Quantized = opt.Quantize;
            if (!cache->Matches(mesh))
                throw std::runtime_error(
                    "PC2 requires a constant topology, single-section companion mesh with matching vertex count");
            int last = opt.Last < 0 ? frames - 1 : opt.Last;
            if (opt.First < 0 || last < opt.First || last >= frames)
                throw std::runtime_error("Invalid PC2 frame range");
            file.seekg(0, std::ios::end);
            if (int64_t(count) * frames > (INT64_MAX - 32) / 12 || file.tellg() != 32 + int64_t(count) * 12 * frames)
                throw std::runtime_error("PC2 length mismatch or variable topology");
            file.seekg(32 + int64_t(count) * 12 * opt.First);
            std::vector<glm::vec3> points(count);
            for (int i = opt.First; i <= last; ++i)
            {
                for (auto& p : points)
                {
                    read(p.x);
                    read(p.y);
                    read(p.z);
                    p = opt.Scale * (opt.ZUp ? glm::vec3(p.x, p.z, -p.y) : p);
                }
                cache->Append(points);
            }
            return cache;
        }
    };

    struct GeometryPlayback
    {
        Ref<const GeometryCache> Source;
        Ref<const MeshAsset>     Mesh;
        Ref<DynamicVertexStream> Stream;
        double                   Clock = 0;
        bool                     TopologyMismatch = false;
        struct Slot
        {
            size_t                 Frame = SIZE_MAX;
            std::vector<glm::vec3> Points, Authored;
        };
        Slot                   Ring[3];
        std::vector<glm::vec3> Positions, Normals;
        void                   Sample(const GeometrySettings& c, double time)
        {
            if (Source != c.Product)
            {
                Source = c.Product;
                for (auto& slot : Ring)
                    slot.Frame = SIZE_MAX;
            }
            const auto count = Source->Frames();
            double     x     = ((time - c.Start) * c.Rate + c.Offset) * Source->FPS;
            if (!count || !std::isfinite(x))
                throw std::runtime_error("Invalid geometry sample");
            if (c.Loop)
            {
                x = std::fmod(x, double(count));
                if (x < 0)
                    x += count;
            }
            x = std::clamp(x, 0., c.Loop ? double(count) : double(count - 1));
            if (c.Nearest)
                x = std::floor(x + .5);
            size_t a = size_t(x) % count, b = (a + 1) % count;
            auto   get = [&](size_t frame, Slot* avoid) {
                for (auto& slot : Ring)
                    if (slot.Frame == frame)
                        return &slot;
                auto* slot = &Ring[frame % 3];
                if (slot == avoid)
                    slot = &Ring[(frame + 1) % 3];
                Source->Decode(frame, slot->Points, &slot->Authored);
                slot->Frame = frame;
                return slot;
            };
            auto* first = get(a, nullptr);
            Positions   = first->Points;
            Normals     = first->Authored;
            float alpha = float(x - std::floor(x));
            if (alpha > 0)
            {
                auto        second = get(b, first);
                const auto& next   = second->Points;
                for (size_t i = 0; i < Normals.size(); ++i)
                    Normals[i] = glm::mix(Normals[i], second->Authored[i], alpha);
                for (size_t i = 0; i < Positions.size(); ++i)
                    Positions[i] = glm::mix(Positions[i], next[i], alpha);
            }
        }
        void Update(const GeometrySettings& c, Ref<const MeshAsset> mesh, double t)
        {
            TopologyMismatch = false;
            if (!mesh || !c.Product || t < c.Start || (c.End > c.Start && t >= c.End))
            {
                Stream.reset();
                return;
            }
            if (!Stream || Mesh != mesh || Source != c.Product)
            {
                Stream.reset();
                const auto& src = mesh->GetData();
                if (!c.Product->Matches(src))
                {
                    TopologyMismatch = true;
                    return;
                }
                Mesh               = mesh;
                Stream             = CreateRef<DynamicVertexStream>();
                auto& d            = Stream->Data;
                d.Vertices         = src.Vertices;
                d.Indices          = src.Indices;
                d.Sections         = src.Sections;
                d.MaterialSlots    = src.MaterialSlots;
                d.Material         = src.Material;
                d.AuthoredMaterial = src.AuthoredMaterial;
                d.SmoothNormals.resize(d.Vertices.size());
            }
            Sample(c, t);
            auto& d = Stream->Data;
            if (!Source->HasNormals)
            {
                Normals.assign(Positions.size(), glm::vec3(0));
                for (size_t i = 0; i + 2 < d.Indices.size(); i += 3)
                {
                    auto a = d.Indices[i], b = d.Indices[i + 1], z = d.Indices[i + 2];
                    auto n = glm::cross(Positions[b] - Positions[a], Positions[z] - Positions[a]);
                    Normals[a] += n;
                    Normals[b] += n;
                    Normals[z] += n;
                }
            }
            Bounds bounds;
            for (size_t i = 0; i < Positions.size(); ++i)
            {
                auto p = Positions[i], n = Normals[i];
                n                      = glm::dot(n, n) > 1e-20f ? glm::normalize(n) : glm::vec3(0, 1, 0);
                d.Vertices[i].Position = {p.x, p.y, p.z};
                d.SmoothNormals[i] = d.Vertices[i].Normal = {n.x, n.y, n.z};
                const auto& tangent                       = mesh->GetData().Vertices[i].Tangent;
                glm::vec3   axis(tangent[0], tangent[1], tangent[2]);
                axis -= n * glm::dot(n, axis);
                if (glm::dot(axis, axis) < 1e-16f)
                    axis = glm::cross(n, std::abs(n.y) < .9f ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0));
                axis                  = glm::normalize(axis);
                d.Vertices[i].Tangent = {axis.x, axis.y, axis.z, tangent[3]};
                bounds.Expand(p);
            }
            d.LocalBounds = d.Sections[0].LocalBounds = bounds;
            ++Stream->Version;
        }
    };
} // namespace Kans
