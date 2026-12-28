#include "kspch.h"
#include "Package.h"
#include <atomic>
#include <set>
#include "Kans3D/Asset/Product/ContentDigest.h"
#include "Kans3D/Asset/Product/TextureProduct.h"
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "Kans3D/Core/Utilities/StringUtils.h"
#include "PackageInternal.h"
#ifdef _WIN32
#include <compressapi.h>
namespace Kans
{
    using namespace Pak;
    PackageKey::~PackageKey() { SecureZeroMemory(Bytes.data(), Bytes.size()); }
    void Pak::Publish(const Path&                             path,
                      const std::function<void(File&)>&       write,
                      const std::function<void(const Path&)>& verify,
                      bool                                    replace)
    {
        auto temp = path;
        temp += "." + SourceAssetID::Generate().ToString() + ".tmp";
        File file;
        file.Handle = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        Check(file.Handle != INVALID_HANDLE_VALUE, "Cannot create temporary game file");
        try
        {
            write(file);
            Check(FlushFileBuffers(file.Handle), "Cannot flush temporary game file");
            Check(CloseHandle(std::exchange(file.Handle, INVALID_HANDLE_VALUE)), "Cannot close temporary game file");
            verify(temp);
            Check(MoveFileExW(
                      temp.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH | (replace ? MOVEFILE_REPLACE_EXISTING : 0)),
                  "Cannot publish game file");
        }
        catch (...)
        {
            if (file.Handle != INVALID_HANDLE_VALUE)
                CloseHandle(std::exchange(file.Handle, INVALID_HANDLE_VALUE));
            if (!DeleteFileW(temp.c_str()))
                std::throw_with_nested(std::runtime_error("Cannot remove temporary game file"));
            throw;
        }
    }
    namespace
    {
        constexpr uint64_t MaxDirectory = 256ull << 20, MaxBlocks = 8000000, MaxEntries = 1000000,
                           BlockSize = 256 << 10;
        struct Compressor
        {
            COMPRESSOR_HANDLE Handle {};
            Compressor()
            {
                Check(CreateCompressor(COMPRESS_ALGORITHM_XPRESS_HUFF, nullptr, &Handle), "Cannot start compression");
            }
            ~Compressor() { CloseCompressor(Handle); }
            bool Pack(Bytes& data)
            {
                Bytes  output(data.size());
                SIZE_T size = 0;
                if (!Compress(Handle, data.data(), data.size(), output.data(), output.size(), &size))
                {
                    Check(GetLastError() == ERROR_INSUFFICIENT_BUFFER, "Game compression failed");
                    return false;
                }
                if (size >= data.size())
                    return false;
                output.resize(size);
                data.swap(output);
                return true;
            }
        };
        void Unpack(Bytes& data, size_t length)
        {
            if (data.size() == length)
                return;
            Bytes               decoded(length);
            DECOMPRESSOR_HANDLE handle {};
            Check(CreateDecompressor(COMPRESS_ALGORITHM_XPRESS_HUFF, nullptr, &handle), "Cannot start decompression");
            SIZE_T size = 0;
            auto   ok   = Decompress(handle, data.data(), data.size(), decoded.data(), length, &size);
            CloseDecompressor(handle);
            Check(ok && size == length, "Cannot decompress game record");
            data.swap(decoded);
        }
        struct Block
        {
            uint64_t FileOffset, Offset;
            uint32_t Plain, Stored;
            uint8_t  Codec;
            void     Encode(Bytes& b) const
            {
                Put(b, FileOffset, 8);
                Put(b, Offset, 8);
                Put(b, Plain, 4);
                Put(b, Stored, 4);
                Put(b, Codec, 1);
            }
            Bytes Associated(const Bytes& header, uint32_t index, uint64_t ordinal) const
            {
                Bytes b(header.begin(), header.begin() + 56);
                Put(b, index, 4);
                Put(b, ordinal, 8);
                Encode(b);
                return b;
            }
        };
        struct Entry
        {
            PackageKind Kind;
            uint32_t    Index;
            uint64_t    Size, First, Count;
            Digest      Hash;
        };
        std::string Hex(const Digest& hash)
        {
            std::string s;
            for (auto byte : hash)
            {
                constexpr char digits[] = "0123456789abcdef";
                s += digits[byte >> 4];
                s += digits[byte & 15];
            }
            return s;
        }
    } // namespace
    struct PackageReader::Mount
    {
        File                          Input;
        Bytes                         Header;
        std::unique_ptr<KeyHandle>    Key;
        std::string                   Config;
        Ref<AssetRegistry>            Products;
        std::map<std::string, Entry>  Entries;
        std::vector<Block>            Blocks;
        mutable std::atomic<uint64_t> Physical {0};
        Bytes                         Decode(const Block& block, const Bytes& aad, uint64_t number) const
        {
            auto bytes = Input.Read(block.FileOffset, block.Stored + (Key ? 16 : 32));
            Physical += bytes.size();
            Protect(bytes, aad, RecordNonce(number), Key.get(), false);
            Unpack(bytes, block.Plain);
            return bytes;
        }
        void Open(const Path& path, const PackageKey& key, bool development)
        {
            Input.Handle = CreateFileW(path.c_str(),
                                       GENERIC_READ,
                                       FILE_SHARE_READ | FILE_SHARE_DELETE,
                                       nullptr,
                                       OPEN_EXISTING,
                                       FILE_FLAG_RANDOM_ACCESS,
                                       nullptr);
            LARGE_INTEGER length {};
            Check(Input.Handle != INVALID_HANDLE_VALUE && GetFileSizeEx(Input.Handle, &length) &&
                  length.QuadPart >= 96);
            Header = Input.Read(0, 96);
            Cursor h {Header};
            Check(h.Get(4) == 0x4b41504b && h.Get(2) == 1);
            const auto flags = h.Get(2);
            Check(flags < 4 && (development || (flags & 1)));
            auto identity = h.Take(48);
            if (flags & 1)
                Key = std::make_unique<KeyHandle>(BCRYPT_AES_GCM_ALG_HANDLE, key);
            else
                Check(std::all_of(identity, identity + 48, [](std::byte b) { return b == std::byte {}; }));
            const uint64_t tag    = Key ? 16 : 32;
            const auto     offset = h.Get(8), stored = h.Get(8), plain = h.Get(8), count = h.Get(8);
            Check(h.Get(8) == 0 && offset >= 96 && offset < uint64_t(length.QuadPart) && stored && stored <= plain &&
                  plain <= MaxDirectory && stored + tag == uint64_t(length.QuadPart) - offset &&
                  ((flags & 2) != 0) == (stored < plain) && count <= MaxBlocks);
            auto   directory = Decode({offset, 0, uint32_t(plain), uint32_t(stored), uint8_t(flags >> 1)}, Header, 0);
            Cursor c {directory};
            Config           = c.Text();
            Products         = CreateRef<AssetRegistry>(Require(DecodeAssetRegistry(c.Text())));
            const auto total = c.Get(4);
            Check(total <= MaxEntries);
            uint64_t           ordinal = 0;
            std::vector<Entry> ordered;
            std::set<AssetID>  ids;
            for (uint32_t i = 0; i < total; ++i)
            {
                auto kind = PackageKind(c.Get(1));
                auto name = c.Text();
                Check(kind >= PackageKind::Product && kind <= PackageKind::ShaderArtifact && !name.empty() &&
                      name.find('\0') == std::string::npos && name.find('\\') == std::string::npos &&
                      name.find(':') == std::string::npos && name.front() != '/' && name.back() != '/' &&
                      ValidPath(name));
                const auto source = c.Get(8), local = c.Get(8);
                Entry      entry {kind, i, c.Get(8)};
                memcpy(entry.Hash.data(), c.Take(32), 32);
                entry.First = c.Get(8);
                entry.Count = c.Get(4);
                Check(entry.Size <= 512ull * 1024 * 1024, "Game file exceeds the product size limit");
                Check(entry.First == ordinal && entry.Count <= count - ordinal &&
                      entry.Size <= entry.Count * BlockSize && Entries.emplace(name, entry).second);
                ordinal += entry.Count;
                ordered.push_back(entry);
                if (kind == PackageKind::Product)
                {
                    AssetID id(SourceAssetID::FromString(Utils::Uint64ToHex(source)), local);
                    auto    record = Products->Find(id, "vulkan12");
                    Check(record && ids.insert(id).second && record->Location.RelativeFile.ToString() == name &&
                          record->Location.ByteSize == entry.Size && record->Location.ContentDigest == Hex(entry.Hash));
                }
                else
                    Check(source == 0 && local == 0);
            }
            Check(ordinal == count && directory.size() - c.Pos == count * 25);
            auto records = Products->GetAllProducts();
            Check(records.size() == ids.size());
            for (const auto& product : records)
                for (auto dependency : product.Metadata.Dependencies)
                    Check(IsBuiltinAsset(dependency) || ids.count(dependency));
            uint64_t physical = 96;
            for (const auto& entry : ordered)
            {
                uint64_t logical = 0;
                for (uint64_t j = 0; j < entry.Count; ++j)
                {
                    Block b {c.Get(8), c.Get(8), uint32_t(c.Get(4)), uint32_t(c.Get(4)), uint8_t(c.Get(1))};
                    Check(b.FileOffset == physical && b.Offset == logical && b.Plain <= BlockSize && b.Stored &&
                          b.Stored <= b.Plain && b.Codec == (b.Stored < b.Plain));
                    physical += b.Stored + tag;
                    logical += b.Plain;
                    Blocks.push_back(b);
                }
                Check(logical == entry.Size);
            }
            Check(physical == offset);
        }
        static bool ValidPath(const std::string& name)
        {
            const auto path = std::filesystem::u8path(name);
            return path.lexically_normal().generic_u8string() == name && *path.begin() != ".." && name != ".";
        }
        Bytes Range(const Entry& entry, uint64_t offset, size_t length, const std::function<bool()>& cancel = {}) const
        {
            Check(offset <= entry.Size && length <= entry.Size - offset, "Read outside game file");
            if (!length && entry.Size)
                return {};
            Bytes result(length);
            auto  end = Blocks.begin() + entry.First + entry.Count;
            auto  it  = std::lower_bound(Blocks.begin() + entry.First, end, offset, [](const Block& b, uint64_t start) {
                return b.Offset + b.Plain <= start;
            });
            for (; it != end && it->Offset < offset + length; ++it)
            {
                if (cancel && cancel())
                    throw std::runtime_error("Export cancelled");
                const uint64_t index = it - Blocks.begin();
                auto           bytes = Decode(*it, it->Associated(Header, entry.Index, index), index + 1);
                auto           start = (std::max)(offset, it->Offset);
                auto           stop  = (std::min)(offset + length, it->Offset + it->Plain);
                if (stop > start)
                    memcpy(result.data() + (start - offset), bytes.data() + (start - it->Offset), stop - start);
            }
            if (length == entry.Size)
                Check(HashBytes(result) == entry.Hash, "Game file digest does not match");
            return result;
        }
        const Entry& Find(const std::string& name) const
        {
            auto it = Entries.find(name);
            if (it == Entries.end())
                throw std::runtime_error("Missing game file: " + name);
            return it->second;
        }
    };
    PackageReader PackageReader::Open(const Path& path, const PackageKey& key, bool development)
    {
        PackageReader reader;
        reader.m_Data = CreateRef<Mount>();
        reader.m_Data->Open(path, key, development);
        return reader;
    }
    Ref<const AssetRegistry> PackageReader::Registry() const { return m_Data->Products; }
    const std::string&       PackageReader::Manifest() const { return m_Data->Config; }
    uint64_t                 PackageReader::BytesRead() const { return m_Data->Physical.load(); }
    PackageBytes
    PackageReader::Read(const std::string& name, PackageKind kind, const std::function<bool()>& cancel) const
    {
        auto& entry = m_Data->Find(name);
        Check(entry.Kind == kind);
        return m_Data->Range(entry, 0, entry.Size, cancel);
    }
    PackageBytes PackageReader::ReadRange(const std::string& name, uint64_t offset, size_t length) const
    {
        return m_Data->Range(m_Data->Find(name), offset, length);
    }
    void PackageReader::Verify() const
    {
        for (const auto& [name, entry] : m_Data->Entries)
            Read(name, entry.Kind);
    }
    std::variant<PackageBytes, AssetError> PackageAssetProvider::Read(const ProductRecord& record) const
    {
        try
        {
            auto current = m_Reader.Registry()->Find(record.Metadata.assetID, record.Target);
            Check(current && SameProductContent(*current, record));
            return m_Reader.Read(current->Location.RelativeFile.ToString(), PackageKind::Product);
        }
        catch (const std::exception& error)
        {
            return AssetError {AssetErrorCode::InvalidData, error.what()};
        }
    }

    std::variant<PackageBytes, AssetError>
    PackageAssetProvider::ReadRange(const ProductRecord& record, uint64_t offset, size_t length) const
    {
        try
        {
            auto current = m_Reader.Registry()->Find(record.Metadata.assetID, record.Target);
            Check(current && SameProductContent(*current, record));
            return m_Reader.ReadRange(current->Location.RelativeFile.ToString(), offset, length);
        }
        catch (const std::exception& error)
        {
            return AssetError {AssetErrorCode::InvalidData, error.what()};
        }
    }
    namespace
    {
        struct StoreRawDirectory
        {};
        PackageKey WriteAttempt(const Path&           path,
                                PackageContents&      contents,
                                const ProjectKey*     project,
                                const PackageOptions& options,
                                bool                  compressDirectory)
        {
            Check(options.Encrypt || options.Development, "Release games require encryption");
            Check(contents.Entries.size() <= MaxEntries, "Too many game files");
            const auto poll = [&] {
                if (options.Cancel && options.Cancel())
                    throw std::runtime_error("Export cancelled");
            };
            poll();
            Bytes header;
            Append(header, "KPAK", 4);
            Put(header, 1, 2);
            Put(header, (options.Encrypt ? 1 : 0) | (compressDirectory ? 2 : 0), 2);
            header.resize(96);
            PackageKey                 key;
            std::unique_ptr<KeyHandle> aes;
            if (options.Encrypt)
            {
                Check(project && project->ID != KeyIdentity {} &&
                          project->Master.Bytes != std::array<unsigned char, 32> {},
                      "Project key is missing");
                memcpy(header.data() + 8, project->ID.data(), 16);
                Pak::Random(header.data() + 24, 32);
                key = Derive(*project, header);
                aes = std::make_unique<KeyHandle>(BCRYPT_AES_GCM_ALG_HANDLE, key);
            }
            std::sort(
                contents.Entries.begin(), contents.Entries.end(), [](const PackageInput& a, const PackageInput& b) {
                    return std::tie(a.Kind, a.Name) < std::tie(b.Kind, b.Name);
                });
            Publish(
                path,
                [&](File& file) {
                    Compressor compressor;
                    file.Write(header);
                    Bytes directory, blocks;
                    String(directory, contents.Manifest);
                    String(directory, Require(EncodeAssetRegistry(contents.Registry)));
                    Put(directory, contents.Entries.size(), 4);
                    uint64_t physical = 96, ordinal = 0;
                    uint32_t index = 0;
                    for (auto& entry : contents.Entries)
                    {
                        poll();
                        const auto start  = physical;
                        auto data   = entry.Load();
                        auto digest = HashBytes(data);
                        Put(directory, uint8_t(entry.Kind), 1);
                        String(directory, entry.Name);
                        Put(directory, entry.ID.GetSourceID().GetUUID(), 8);
                        Put(directory, entry.ID.GetLocalID(), 8);
                        Put(directory, data.size(), 8);
                        Append(directory, digest.data(), 32);
                        auto first = ordinal;
                        Put(directory, first, 8);
                        std::vector<uint64_t> boundaries;
                        if (entry.Kind == PackageKind::Product && data.size() >= 48 && !memcmp(data.data(), "KTEX", 4))
                        {
                            auto layout = Require(ReadTextureLayout(data.data(), data.size()));
                            if (layout.Metadata.Kind == TextureKind::Texture2D)
                                for (size_t i = 0; i <= layout.Tail; ++i)
                                    boundaries.push_back(layout.Offsets[i]);
                        }
                        boundaries.push_back(data.size());
                        for (uint64_t offset = 0; offset < data.size();)
                        {
                            poll();
                            Check(ordinal < MaxBlocks, "Too many game blocks");
                            const auto length =
                                (std::min<uint64_t>)(BlockSize,
                                                     *std::upper_bound(boundaries.begin(), boundaries.end(), offset) -
                                                         offset);
                            Bytes bytes(data.begin() + offset, data.begin() + offset + length);
                            auto  packed = compressor.Pack(bytes);
                            Block block {physical, offset, uint32_t(length), uint32_t(bytes.size()), uint8_t(packed)};
                            block.Encode(blocks);
                            Protect(bytes,
                                    block.Associated(header, index, ordinal),
                                    RecordNonce(ordinal + 1),
                                    aes.get(),
                                    true);
                            file.Write(bytes);
                            physical += bytes.size();
                            offset += length;
                            ++ordinal;
                        }
                        if (options.Stored)
                            options.Stored(entry.Name, physical - start);
                        Put(directory, ordinal - first, 4);
                        ++index;
                        Check(directory.size() + blocks.size() <= MaxDirectory, "Game directory is too large");
                    }
                    Append(directory, blocks.data(), blocks.size());
                    auto plain = directory.size();
                    if (compressDirectory && !compressor.Pack(directory))
                        throw StoreRawDirectory {};
                    header.resize(56);
                    Put(header, physical, 8);
                    Put(header, directory.size(), 8);
                    Put(header, plain, 8);
                    Put(header, ordinal, 8);
                    Put(header, 0, 8);
                    Protect(directory, header, RecordNonce(0), aes.get(), true);
                    file.Write(directory);
                    Check(SetFilePointerEx(file.Handle, {}, nullptr, FILE_BEGIN), "Cannot finish game file");
                    file.Write(header);
                },
                [&](const Path& temporary) {
                    poll();
                    auto reader = PackageReader::Open(temporary, key, options.Development);
                    for (const auto& entry : contents.Entries)
                    {
                        poll();
                        reader.Read(entry.Name, entry.Kind, options.Cancel);
                    }
                    poll();
                },
                true);
            return key;
        }
    } // namespace
    PackageKey ExportPackageWriter::Write(const Path&           path,
                                          PackageContents       contents,
                                          const ProjectKey*     project,
                                          const PackageOptions& options)
    {
        // The directory codec is part of every block's authenticated header. Tiny directories
        // may not compress. Retry those with a fresh salt instead of changing the header in place.
        try
        {
            return WriteAttempt(path, contents, project, options, true);
        }
        catch (const StoreRawDirectory&)
        {
            return WriteAttempt(path, contents, project, options, false);
        }
    }
} // namespace Kans
#else
namespace Kans
{
    PackageKey::~PackageKey() = default;
}
#endif
