#include "Signing.h"
#include "Internal.h"
#ifdef _WIN32
#include <windows.h>

#include <bcrypt.h>
#else
#include <openssl/ec.h>
#include <openssl/obj_mac.h>
#endif

namespace Kans::Hub
{
    namespace
    {
        using Bytes = std::vector<unsigned char>;

        std::string Hex(const Bytes& data)
        {
            const char  digits[] = "0123456789abcdef";
            std::string result;
            for (auto byte : data)
            {
                result += digits[byte >> 4];
                result += digits[byte & 15];
            }
            return result;
        }

        Bytes Decode(const std::string& text, size_t count)
        {
            if (text.size() != 2 * count)
                throw Error(Code::Invalid, "Wrong signing key or signature length");
            auto digit = [](char c) -> int {
                if (c >= '0' && c <= '9')
                    return c - '0';
                if (c >= 'a' && c <= 'f')
                    return c - 'a' + 10;
                throw Error(Code::Invalid, "Expected lowercase hexadecimal key or signature");
            };
            Bytes result(count);
            for (size_t i = 0; i < count; ++i)
                result[i] = static_cast<unsigned char>(digit(text[i * 2]) * 16 + digit(text[i * 2 + 1]));
            return result;
        }

        void Require(bool ok)
        {
            if (!ok)
                throw Error(Code::Invalid, "Catalog signature or signing key is invalid");
        }
        Bytes Digest(const std::string& bytes) { return Decode(ComputeContentDigest(bytes.data(), bytes.size()), 32); }
#ifdef _WIN32
        struct Key
        {
            BCRYPT_KEY_HANDLE Handle = nullptr;
            ~Key()
            {
                if (Handle)
                    BCryptDestroyKey(Handle);
            }
            void Import(const std::string& text, bool secret)
            {
                auto               data = Decode(text, secret ? 96 : 64);
                BCRYPT_ECCKEY_BLOB header {
                    ULONG(secret ? BCRYPT_ECDSA_PRIVATE_P256_MAGIC : BCRYPT_ECDSA_PUBLIC_P256_MAGIC), 32};
                auto start = reinterpret_cast<unsigned char*>(&header);
                data.insert(data.begin(), start, start + sizeof(header));
                Require(BCryptImportKeyPair(BCRYPT_ECDSA_P256_ALG_HANDLE,
                                            nullptr,
                                            secret ? BCRYPT_ECCPRIVATE_BLOB : BCRYPT_ECCPUBLIC_BLOB,
                                            &Handle,
                                            data.data(),
                                            ULONG(data.size()),
                                            0) >= 0);
            }
        };
#else
        using Key       = std::unique_ptr<EC_KEY, decltype(&EC_KEY_free)>;
        using Signature = std::unique_ptr<ECDSA_SIG, decltype(&ECDSA_SIG_free)>;
        using Number    = std::unique_ptr<BIGNUM, decltype(&BN_clear_free)>;
        Key NewKey()
        {
            Key key(EC_KEY_new_by_curve_name(NID_X9_62_prime256v1), EC_KEY_free);
            Require(bool(key));
            return key;
        }
        Number Part(const Bytes& data, size_t offset)
        {
            Number number(BN_bin2bn(data.data() + offset, 32, nullptr), BN_clear_free);
            Require(bool(number));
            return number;
        }
        Key Import(const std::string& text, bool secret)
        {
            auto data = Decode(text, secret ? 96 : 64);
            auto key  = NewKey();
            data.insert(data.begin(), 4);
            Require(EC_KEY_oct2key(key.get(), data.data(), 65, nullptr) == 1);
            if (secret)
                Require(EC_KEY_set_private_key(key.get(), Part(data, 65).get()) == 1);
            Require(EC_KEY_check_key(key.get()) == 1);
            return key;
        }
#endif
    } // namespace

    std::string GenerateKey()
    {
#ifdef _WIN32
        Key key;
        Require(BCryptGenerateKeyPair(BCRYPT_ECDSA_P256_ALG_HANDLE, &key.Handle, 256, 0) >= 0);
        Require(BCryptFinalizeKeyPair(key.Handle, 0) >= 0);
        Bytes data(sizeof(BCRYPT_ECCKEY_BLOB) + 96);
        ULONG size = 0;
        Require(BCryptExportKey(
                    key.Handle, nullptr, BCRYPT_ECCPRIVATE_BLOB, data.data(), ULONG(data.size()), &size, 0) >= 0 &&
                size == data.size());
        data.erase(data.begin(), data.begin() + sizeof(BCRYPT_ECCKEY_BLOB));
#else
        auto key = NewKey();
        Require(EC_KEY_generate_key(key.get()) == 1);
        Bytes data(97);
        Require(EC_POINT_point2oct(EC_KEY_get0_group(key.get()),
                                   EC_KEY_get0_public_key(key.get()),
                                   POINT_CONVERSION_UNCOMPRESSED,
                                   data.data(),
                                   65,
                                   nullptr) == 65);
        Require(BN_bn2binpad(EC_KEY_get0_private_key(key.get()), data.data() + 65, 32) == 32);
        data.erase(data.begin());
#endif
        return Hex(data);
    }

    std::string Sign(const std::string& privateKey, const std::string& bytes)
    {
        auto  hash = Digest(bytes);
        Bytes result(64);
#ifdef _WIN32
        Key key;
        key.Import(privateKey, true);
        ULONG size = 0;
        Require(BCryptSignHash(key.Handle, nullptr, hash.data(), 32, result.data(), 64, &size, 0) >= 0 && size == 64);
#else
        auto      key = Import(privateKey, true);
        Signature sig(ECDSA_do_sign(hash.data(), 32, key.get()), ECDSA_SIG_free);
        Require(bool(sig));
        Require(BN_bn2binpad(ECDSA_SIG_get0_r(sig.get()), result.data(), 32) == 32);
        Require(BN_bn2binpad(ECDSA_SIG_get0_s(sig.get()), result.data() + 32, 32) == 32);
#endif
        return Hex(result);
    }

    void Verify(const std::string& publicKey, const std::string& bytes, const std::string& signature)
    {
        auto hash = Digest(bytes);
        auto data = Decode(signature, 64);
#ifdef _WIN32
        Key key;
        key.Import(publicKey, false);
        Require(BCryptVerifySignature(key.Handle, nullptr, hash.data(), 32, data.data(), 64, 0) >= 0);
#else
        auto      key = Import(publicKey, false);
        auto      r   = Part(data, 0);
        auto      s   = Part(data, 32);
        Signature sig(ECDSA_SIG_new(), ECDSA_SIG_free);
        Require(sig && ECDSA_SIG_set0(sig.get(), r.get(), s.get()) == 1);
        r.release();
        s.release();
        Require(ECDSA_do_verify(hash.data(), 32, sig.get(), key.get()) == 1);
#endif
    }
} // namespace Kans::Hub
