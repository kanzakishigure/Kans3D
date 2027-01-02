#pragma once
#ifdef _WIN32
#include <windows.h>

#include <bcrypt.h>
#include "Package.h"
namespace Kans::Pak
{
    using Bytes = PackageBytes;
    using Path  = std::filesystem::path;
    inline void Check(bool ok, const char* message = "Game package is damaged or belongs to another game")
    {
        if (!ok)
            throw std::runtime_error(message);
    }
    template<class T>
    T Require(std::variant<T, AssetError> result)
    {
        if (auto error = std::get_if<AssetError>(&result))
            throw std::runtime_error(error->Message);
        return std::get<T>(std::move(result));
    }
    inline PUCHAR Ptr(const void* p) { return (PUCHAR)p; }
    inline void   Append(Bytes& b, const void* p, size_t n)
    {
        auto start = static_cast<const std::byte*>(p);
        if (n)
            b.insert(b.end(), start, start + n);
    }
    inline void Put(Bytes& b, uint64_t value, unsigned n)
    {
        for (unsigned i = 0; i < n; ++i)
            b.push_back(std::byte(value >> (8 * i)));
    }
    inline void String(Bytes& b, const std::string& s)
    {
        Check(s.size() <= UINT32_MAX);
        Put(b, s.size(), 4);
        Append(b, s.data(), s.size());
    }
    struct Cursor
    {
        const Bytes&     Data;
        size_t           Pos = 0;
        const std::byte* Take(size_t n)
        {
            Check(n <= Data.size() - Pos);
            Pos += n;
            return Data.data() + Pos - n;
        }
        uint64_t Get(unsigned n)
        {
            auto     p     = Take(n);
            uint64_t value = 0;
            for (unsigned i = 0; i < n; ++i)
                value |= uint64_t(p[i]) << (8 * i);
            return value;
        }
        std::string Text()
        {
            auto n = Get(4);
            return {reinterpret_cast<const char*>(Take(n)), size_t(n)};
        }
    };
    inline void Random(void* p, ULONG size)
    {
        Check(BCryptGenRandom(nullptr, Ptr(p), size, BCRYPT_USE_SYSTEM_PREFERRED_RNG) >= 0,
              "Could not generate random bytes");
    }
    struct KeyHandle
    {
        BCRYPT_KEY_HANDLE Value = nullptr;
        KeyHandle(BCRYPT_ALG_HANDLE algorithm, const PackageKey& key)
        {
            Check(BCryptGenerateSymmetricKey(algorithm, &Value, nullptr, 0, Ptr(key.Bytes.data()), 32, 0) >= 0,
                  "Cannot prepare package key");
        }
        ~KeyHandle() { BCryptDestroyKey(Value); }
    };
    inline PackageKey Derive(const ProjectKey& project, const Bytes& header)
    {
        KeyHandle        input(BCRYPT_SP800108_CTR_HMAC_ALG_HANDLE, project.Master);
        char             label[]  = "Kans3D-KPAK-v1";
        wchar_t          hash[]   = BCRYPT_SHA256_ALGORITHM;
        BCryptBuffer     params[] = {{sizeof(hash), KDF_HASH_ALGORITHM, hash},
                                     {sizeof(label) - 1, KDF_LABEL, label},
                                     {48, KDF_CONTEXT, Ptr(header.data() + 8)}};
        BCryptBufferDesc desc {BCRYPTBUFFER_VERSION, 3, params};
        PackageKey       result;
        ULONG            size = 0;
        Check(BCryptKeyDerivation(input.Value, &desc, result.Bytes.data(), 32, &size, 0) >= 0 && size == 32,
              "Cannot derive package key");
        return result;
    }
    using Nonce = std::array<unsigned char, 12>;
    inline Nonce RecordNonce(uint64_t number)
    {
        Nonce nonce {};
        for (int i = 0; i < 8; ++i)
            nonce[11 - i] = static_cast<unsigned char>(number >> (8 * i));
        return nonce;
    }
    using Digest = std::array<unsigned char, 32>;
    inline Digest HashBytes(const Bytes& data)
    {
        Digest result {};
        Check(data.size() <= ULONG_MAX &&
                  BCryptHash(
                      BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, Ptr(data.data()), ULONG(data.size()), result.data(), 32) >=
                      0,
              "Cannot check package data");
        return result;
    }
    inline void Protect(Bytes& data, const Bytes& aad, Nonce nonce, const KeyHandle* key, bool writing)
    {
        const size_t tag = key ? 16 : 32;
        if (writing)
            data.resize(data.size() + tag);
        Check(data.size() > tag && data.size() <= ULONG_MAX);
        const ULONG n     = ULONG(data.size() - tag);
        auto        bytes = Ptr(data.data());
        if (!key)
        {
            Bytes input = aad;
            Append(input, bytes, n);
            auto digest = HashBytes(input);
            if (writing)
                memcpy(bytes + n, digest.data(), tag);
            else
                Check(!memcmp(bytes + n, digest.data(), tag));
        }
        else
        {
            BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
            BCRYPT_INIT_AUTH_MODE_INFO(info);
            info.pbNonce    = nonce.data();
            info.cbNonce    = 12;
            info.pbAuthData = Ptr(aad.data());
            info.cbAuthData = ULONG(aad.size());
            info.pbTag      = bytes + n;
            info.cbTag      = 16;
            ULONG      size = 0;
            const auto status =
                (writing ? BCryptEncrypt : BCryptDecrypt)(key->Value, bytes, n, &info, nullptr, 0, bytes, n, &size, 0);
            if (status < 0 || size != n)
            {
                SecureZeroMemory(bytes, n);
                throw std::runtime_error(writing ? "Could not encrypt game data" :
                                                   "Game package is damaged or belongs to another game");
            }
        }
        if (!writing)
            data.resize(n);
    }
    struct File
    {
        HANDLE Handle = INVALID_HANDLE_VALUE;
        ~File()
        {
            if (Handle != INVALID_HANDLE_VALUE)
                CloseHandle(Handle);
        }
        void Write(const Bytes& bytes)
        {
            DWORD sent = 0;
            Check(WriteFile(Handle, bytes.data(), DWORD(bytes.size()), &sent, nullptr) && sent == bytes.size(),
                  "Cannot write game file");
        }
        Bytes Read(uint64_t offset, size_t size) const
        {
            Bytes      bytes(size);
            OVERLAPPED pos {};
            pos.Offset     = DWORD(offset);
            pos.OffsetHigh = DWORD(offset >> 32);
            DWORD got      = 0;
            Check(ReadFile(Handle, bytes.data(), DWORD(size), &got, &pos) && got == size, "Cannot read game file");
            return bytes;
        }
    };
    void Publish(const Path&                             path,
                 const std::function<void(File&)>&       write,
                 const std::function<void(const Path&)>& verify,
                 bool                                    replace);
} // namespace Kans::Pak
#endif
