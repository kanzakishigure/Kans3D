#pragma once

#include <array>
#include <chrono>
#include <deque>
#include <future>
#include <map>
#include "Kans3D/Renderer/Resource/TextureStreamingSettings.h"
#include "Texture.h"

namespace Kans
{
    inline constexpr uint32_t TextureDemandInterval = 4;
    bool                      TextureDemandDue(uint64_t instance, uint64_t frame);
    uint32_t                  WantedTextureMip(uint32_t extent, uint32_t tail, float projectedPixels, float uvSpan);

    class TextureStreaming
    {
    public:
        TextureStreaming();
        bool Enabled() const { return m_Enabled; }
        bool Active() const { return m_Enabled && m_Frame != 0; }
        bool
        BeginFrame(RenderHardware::Device& device, uint64_t budget, uint64_t uploadBudget, bool asyncUpload = false);
        void Load(const Ref<const TextureAsset>& source, const std::shared_ptr<RenderHardware::Device>& device);
        void Remove(AssetID id);
        void Clear();
        void Want(AssetID id, float projectedPixels, float uvSpan);
        Ref<Texture2D>        Get(AssetID id) const;
        bool                  Replacing(AssetID id) const;
        TextureStreamingStats GetStats() const;

    private:
        using Image = RenderHardware::Handle<RenderHardware::Texture>;
        struct Entry
        {
            Ref<const TextureAsset>  Source;
            std::shared_ptr<int>     Ticket;
            bool                     Failed = false;
            uint64_t LevelBytes(uint32_t level) const { return std::get<uint64_t>(TextureMipByteSize(Data(), level)); }
            std::optional<TextureData> Decoded;
            const TextureData&         Data() const { return Decoded ? *Decoded : Source->Resident(); }
            Ref<Texture2D>             Texture, Previous;
            Image                    Upload;
            uint32_t                 Tail = 0, First = 0, UploadFirst = 0, UploadMip = 0, FinestWanted = 0;
            size_t                   UploadedBlocks = 0;
            uint64_t                 UpgradeBytes   = 0;
            std::array<uint64_t, 32> WantedAt {};
        };

        struct ReadJob
        {
            AssetID                  ID;
            std::weak_ptr<int>       Ticket;
            uint32_t                 Level;
            uint64_t                 Bytes;
            std::future<TextureData> Result;
        };
        std::deque<ReadJob> m_Reads;
        void                PollReads();
        void                RequestLevel(Entry& entry, uint32_t level);
        uint32_t Wanted(const Entry& entry) const;
        void     Advance(Entry& entry, RenderHardware::Device& device, uint32_t first);
        void     Publish(Entry& entry, Image image, uint32_t first);
        bool     Evict(RenderHardware::Device& device, bool unusedOnly, const Entry* excluded = nullptr);
        void     Retire(Image image);

        std::map<AssetID, Entry>                          m_Entries;
        std::vector<std::weak_ptr<RenderHardware::Texture>> m_Retired;
        std::deque<std::chrono::steady_clock::time_point> m_Evictions;
        std::shared_ptr<RenderHardware::Device>           m_Device;
        uint64_t m_Frame = 0, m_Budget = 0, m_UploadBudget = 0, m_Uploaded = 0, m_ResidentBytes = 0;
        double   m_UploadMilliseconds = 0;
        bool     m_Enabled, m_Changed = false, m_AsyncUpload = false;
    };
} // namespace Kans
