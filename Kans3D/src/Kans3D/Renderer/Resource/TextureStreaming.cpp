#include "kspch.h"
#include "TextureStreaming.h"
#include "Kans3D/Asset/Runtime/TextureBlocks.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace Kans
{
    namespace
    {
        uint32_t TailMip(const TextureData& data)
        {
            uint32_t       tail   = 0;
            const uint32_t extent = (std::max)(data.Width, data.Height);
            while (tail + 1 < data.Mips.size() && (extent >> tail) > 64)
                ++tail;
            return tail;
        }

        uint64_t ImageBytes(const Ref<RenderHardware::Texture>& image)
        {
            return image ? image->GetAllocationBytes() : 0;
        }
    } // namespace

    bool TextureDemandDue(uint64_t instance, uint64_t frame)
    {
        return instance % TextureDemandInterval == frame % TextureDemandInterval;
    }

    uint32_t WantedTextureMip(uint32_t extent, uint32_t tail, float projectedPixels, float uvSpan)
    {
        if (uvSpan <= 0.f)
            return 0;
        if (projectedPixels <= 0.f)
            return tail;
        const float lod = std::log2(float(extent) * uvSpan / projectedPixels);
        return lod > 0.f ? uint32_t((std::min)(lod, float(tail))) : 0;
    }

    TextureStreaming::TextureStreaming() :
        m_Enabled([] {
            const char* setting = std::getenv("KANS_STREAMING");
            return !setting || std::string_view(setting) != "0";
        }())
    {}

    void TextureStreaming::Load(const Ref<const TextureAsset>&                 source,
                                const std::shared_ptr<RenderHardware::Device>& device)
    {
        std::optional<TextureData> decoded;
        if (Texture2D::ProductNeedsDecoding(source->GetData(), *device))
        {
            auto result = DecodeTextureBlocks(source->GetData());
            if (const auto* error = std::get_if<AssetError>(&result))
                throw std::runtime_error(error->Message);
            decoded = std::get<TextureData>(std::move(result));
        }
        m_Device = device;
        Remove(source->assetID);
        auto& entry        = m_Entries[source->assetID];
        entry.Source       = source;
        entry.Decoded      = std::move(decoded);
        entry.FinestWanted = entry.First = entry.Tail = TailMip(entry.Data());
        Advance(entry, *device, entry.Tail);
    }

    void TextureStreaming::Remove(AssetID id)
    {
        const auto found = m_Entries.find(id);
        if (found == m_Entries.end())
            return;
        if (const auto& texture = found->second.Texture)
        {
            const auto& image = texture->GetResource();
            m_ResidentBytes -= ImageBytes(image);
            Retire(image);
            m_Changed = true;
        }
        Retire(std::move(found->second.Upload));
        m_Entries.erase(found);
    }

    void TextureStreaming::Clear()
    {
        while (!m_Entries.empty())
            Remove(m_Entries.begin()->first);
    }

    void TextureStreaming::Want(AssetID id, float projectedPixels, float uvSpan)
    {
        const auto found = m_Entries.find(id);
        if (found == m_Entries.end())
            return;
        auto&       entry  = found->second;
        const auto& data   = entry.Data();
        const auto  mip    = WantedTextureMip((std::max)(data.Width, data.Height), entry.Tail, projectedPixels, uvSpan);
        entry.FinestWanted = (std::min)(entry.FinestWanted, mip);
        for (uint32_t level = mip; level < entry.Tail; ++level)
            entry.WantedAt[level] = m_Frame;
    }

    Ref<Texture2D> TextureStreaming::Get(AssetID id) const
    {
        const auto entry = m_Entries.find(id);
        return entry == m_Entries.end() ? nullptr : entry->second.Texture;
    }

    uint32_t TextureStreaming::Wanted(const Entry& entry) const
    {
        for (uint32_t level = 0; level < entry.Tail; ++level)
            if (entry.WantedAt[level] && m_Frame - entry.WantedAt[level] <= TextureDemandInterval)
                return level;
        return entry.Tail;
    }

    bool TextureStreaming::BeginFrame(RenderHardware::Device& device,
                                      uint64_t                budget,
                                      uint64_t                uploadBudget,
                                      bool                    asyncUpload)
    {
        if (!m_Enabled)
            return false;
        const auto serial = device.GetFrameSerials().first;
        if (m_Frame == serial)
            return false;
        m_Frame              = serial;
        m_Budget             = budget;
        m_UploadBudget       = uploadBudget;
        m_AsyncUpload        = asyncUpload;
        m_Uploaded           = 0;
        m_UploadMilliseconds = 0;
        m_Retired.erase(
            std::remove_if(m_Retired.begin(), m_Retired.end(), [](const auto& image) { return image.expired(); }),
            m_Retired.end());
        const auto oldest = std::chrono::steady_clock::now() - std::chrono::seconds(1);
        while (!m_Evictions.empty() && m_Evictions.front() <= oldest)
            m_Evictions.pop_front();
        for (auto& [id, entry] : m_Entries)
            if (!entry.Texture)
                Advance(entry, device, entry.Tail);
        while (m_ResidentBytes > m_Budget && Evict(device, false))
        {
        }
        for (auto& [id, entry] : m_Entries)
        {
            if (!entry.Texture || m_Uploaded == m_UploadBudget)
                continue;
            if (entry.Upload)
            {
                if (m_ResidentBytes + entry.UpgradeBytes <= m_Budget)
                    Advance(entry, device, entry.UploadFirst);
                else
                    Retire(std::move(entry.Upload));
                continue;
            }
            const uint32_t wanted = Wanted(entry);
            if (wanted >= entry.First)
                continue;
            const auto& mips = entry.Data().Mips;
            while (m_ResidentBytes + mips[entry.First - 1].Pixels.size() > m_Budget && Evict(device, true, &entry))
            {
            }
            uint64_t bytes = m_ResidentBytes;
            uint32_t first = entry.First;
            while (first > wanted && bytes + mips[first - 1].Pixels.size() <= m_Budget)
                bytes += mips[--first].Pixels.size();
            // Allocate the final image directly. If allocation padding exceeds the
            // estimate, retry with fewer levels while preserving the resident image.
            for (; first < entry.First; ++first)
            {
                Advance(entry, device, first);
                if (entry.Upload || entry.First == first)
                    break;
            }
        }
        return std::exchange(m_Changed, false);
    }

    void TextureStreaming::Advance(Entry& entry, RenderHardware::Device& device, uint32_t first)
    {
        const auto& data = entry.Data();
        if (m_Uploaded == m_UploadBudget)
            return;
        const auto start = std::chrono::steady_clock::now();
        if (m_AsyncUpload && !entry.Texture && !entry.Upload)
        {
            uint64_t bytes = 0;
            for (size_t mip = first; mip < data.Mips.size(); ++mip)
                bytes += data.Mips[mip].Pixels.size();
            if (bytes <= m_UploadBudget - m_Uploaded)
            {
                auto image = device.CreateTexture(Texture2D::ProductDescription(data, first));
                Texture2D::UploadProductMips(device, image, data, first, true);
                m_Uploaded += bytes;
                Publish(entry, std::move(image), first);
                m_UploadMilliseconds +=
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
                return;
            }
        }
        const bool newImage = !entry.Upload;
        if (newImage)
        {
            auto image = device.CreateTexture(Texture2D::ProductDescription(data, first));
            if (entry.Texture)
            {
                const auto current = ImageBytes(entry.Texture->GetResource());
                entry.UpgradeBytes = (std::max)(current, ImageBytes(image)) - current;
                if (m_ResidentBytes + entry.UpgradeBytes > m_Budget)
                    return;
            }
            entry.Upload         = std::move(image);
            entry.UploadFirst    = first;
            entry.UploadMip      = first;
            entry.UploadedBlocks = 0;
        }
        const uint32_t end      = entry.Texture ? entry.First : uint32_t(data.Mips.size());
        auto           commands = device.CreateCommandList();
        bool           recorded = false;
        if (newImage && entry.Texture)
        {
            // Initialize the retained tail before streaming finer block regions.
            for (uint32_t mip = end; mip < data.Mips.size(); ++mip)
                commands->CopyTexture(entry.Texture->GetResource(), {mip - end, 0}, entry.Upload, {mip - first, 0});
            recorded = true;
        }
        const auto block      = IsBlockCompressed(data.Format) ? 4u : 1u;
        const auto blockBytes = TexturePixelBlockBytes(data.Format);
        while (entry.UploadMip < end)
        {
            const auto mip             = entry.UploadMip;
            const auto width           = (std::max)(1u, data.Width >> mip);
            const auto height          = (std::max)(1u, data.Height >> mip);
            const auto blockWidth      = RenderHardware::TextureBlockCount(width, block);
            const auto blockHeight     = RenderHardware::TextureBlockCount(height, block);
            const auto availableBlocks = (m_UploadBudget - m_Uploaded) / blockBytes;
            if (!availableBlocks)
                break;
            const auto blockX  = uint32_t(entry.UploadedBlocks % blockWidth);
            const auto blockY  = uint32_t(entry.UploadedBlocks / blockWidth);
            const auto columns = uint32_t((std::min)(availableBlocks, uint64_t(blockWidth - blockX)));
            const auto rows = columns == blockWidth ?
                                  uint32_t((std::min)(availableBlocks / blockWidth, uint64_t(blockHeight - blockY))) :
                                  1u;
            const auto x    = blockX * block;
            const auto y    = blockY * block;
            Texture2D::RecordProductRegion(device,
                                           *commands,
                                           entry.Upload,
                                           data,
                                           mip,
                                           mip - first,
                                           x,
                                           y,
                                           (std::min)(columns * block, width - x),
                                           (std::min)(rows * block, height - y));
            recorded = true;
            entry.UploadedBlocks += size_t(columns) * rows;
            m_Uploaded += size_t(columns) * rows * blockBytes;
            if (entry.UploadedBlocks == size_t(blockWidth) * blockHeight)
            {
                ++entry.UploadMip;
                entry.UploadedBlocks = 0;
            }
        }
        const bool complete = entry.UploadMip == end;
        if (recorded || complete)
            device.Submit(commands);
        if (complete)
            Publish(entry, std::move(entry.Upload), first);
        m_UploadMilliseconds +=
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    }

    void TextureStreaming::Publish(Entry& entry, Image image, uint32_t first)
    {
        m_ResidentBytes += ImageBytes(image);
        if (entry.Texture)
        {
            auto previous = std::exchange(entry.Texture->m_Image, std::move(image));
            m_ResidentBytes -= ImageBytes(previous);
            Retire(std::move(previous));
            m_Changed = true;
        }
        else
        {
            const auto& data       = entry.Data();
            entry.Texture          = CreateRef<Texture2D>(m_Device, std::move(image), Texture2D::ProductSampling(data));
            entry.Texture->assetID = entry.Source->assetID;
            entry.Texture->m_Width = data.Width;
            entry.Texture->m_Height = data.Height;
        }
        entry.First        = first;
        entry.UpgradeBytes = 0;
    }

    bool TextureStreaming::Evict(RenderHardware::Device& device, bool unusedOnly, const Entry* excluded)
    {
        Entry* victim = nullptr;
        for (auto& [id, entry] : m_Entries)
            if (&entry != excluded && entry.Texture && entry.First < entry.Tail &&
                (!unusedOnly || Wanted(entry) > entry.First) &&
                (!victim || entry.WantedAt[entry.First] < victim->WantedAt[victim->First]))
                victim = &entry;
        if (!victim)
            return false;
        const auto&    data     = victim->Data();
        const uint32_t first    = victim->First + 1;
        auto           next     = device.CreateTexture(Texture2D::ProductDescription(data, first));
        auto           commands = device.CreateCommandList();
        for (uint32_t mip = first; mip < data.Mips.size(); ++mip)
            commands->CopyTexture(victim->Texture->GetResource(), {mip - victim->First, 0}, next, {mip - first, 0});
        device.Submit(commands);
        Retire(std::move(victim->Upload));
        Publish(*victim, std::move(next), first);
        m_Evictions.push_back(std::chrono::steady_clock::now());
        return true;
    }

    void TextureStreaming::Retire(Image image)
    {
        // Sampling and copy commands retain the image. Track its lifetime for memory statistics.
        if (image)
            m_Retired.emplace_back(image);
    }

    TextureStreamingStats TextureStreaming::GetStats() const
    {
        TextureStreamingStats stats;
        stats.ResidentBytes      = m_ResidentBytes;
        stats.BudgetBytes        = m_Budget;
        stats.UploadedBytes      = m_Uploaded;
        stats.UploadMilliseconds = m_UploadMilliseconds;
        stats.EvictionsPerSecond = uint32_t(m_Evictions.size());
        for (const auto& [id, entry] : m_Entries)
        {
            stats.PendingUploads += !entry.Texture || Wanted(entry) < entry.First || bool(entry.Upload);
            stats.PendingBytes += ImageBytes(entry.Upload);
            ++stats.TextureCount;
            const auto levels = uint32_t(entry.Source->GetData().Mips.size());
            stats.TotalMips += levels;
            stats.EstimatedSampledMips += levels - entry.FinestWanted;
        }
        for (const auto& image : m_Retired)
            stats.RetiringBytes += ImageBytes(image.lock());
        return stats;
    }
} // namespace Kans
