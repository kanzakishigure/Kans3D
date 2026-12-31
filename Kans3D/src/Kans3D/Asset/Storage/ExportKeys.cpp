#include "kspch.h"
#include "ExportKeys.h"
#include "PackageInternal.h"
#ifdef _WIN32
#include <shlobj.h>
#include <wincrypt.h>
namespace Kans
{
    using namespace Pak;
    namespace
    {
        std::string Identity(const KeyIdentity& id)
        {
            constexpr char digits[] = "0123456789abcdef";
            std::string    text;
            for (auto byte : id)
            {
                text += digits[byte >> 4];
                text += digits[byte & 15];
            }
            return text;
        }
        Path Location(const Path& folder, const std::string& id)
        {
            Check(id.size() == 32 && id.find_first_not_of("0123456789abcdef") == std::string::npos,
                  "Invalid project key ID");
            return folder / (id + ".key");
        }
        struct ProtectedBlob
        {
            DATA_BLOB Value {};
            ~ProtectedBlob()
            {
                if (Value.pbData)
                {
                    SecureZeroMemory(Value.pbData, Value.cbData);
                    LocalFree(Value.pbData);
                }
            }
        };
        PackageKey PasswordKey(const std::string& password, const unsigned char* salt)
        {
            Check(!password.empty() && password.size() <= ULONG_MAX, "Enter a backup password");
            PackageKey key;
            Check(BCryptDeriveKeyPBKDF2(BCRYPT_HMAC_SHA256_ALG_HANDLE,
                                        Ptr(password.data()),
                                        ULONG(password.size()),
                                        Ptr(salt),
                                        16,
                                        600000,
                                        key.Bytes.data(),
                                        32,
                                        0) >= 0,
                  "Cannot protect project key");
            return key;
        }
        void SaveNew(const Path& path, const Bytes& data)
        {
            Publish(
                path,
                [&](File& file) { file.Write(data); },
                [&](const Path& temp) { Check(Require(ReadProductFile(temp)) == data, "Could not check saved key"); },
                false);
        }
    } // namespace
    ExportKeys::ExportKeys()
    {
        PWSTR folder = nullptr;
        Check(SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &folder)),
              "Cannot find user data folder");
        m_Folder = Path(folder) / "Kans3D" / "ExportKeys";
        CoTaskMemFree(folder);
    }
    void ExportKeys::Store(const ProjectKey& project) const
    {
        auto path = Location(m_Folder, Identity(project.ID));
        std::filesystem::create_directories(m_Folder);
        DATA_BLOB     input {32, Ptr(project.Master.Bytes.data())}, entropy {16, Ptr(project.ID.data())};
        ProtectedBlob blob;
        Check(CryptProtectData(&input, nullptr, &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &blob.Value),
              "Cannot protect project key");
        Bytes data;
        Append(data, blob.Value.pbData, blob.Value.cbData);
        SaveNew(path, data);
    }
    ProjectKey ExportKeys::Load(const std::string& identity) const
    {
        Check(!identity.empty(), "Create or import a project key before exporting");
        auto path = Location(m_Folder, identity);
        Check(std::filesystem::exists(path), "Project key is missing. Import its backup before exporting");
        auto       data = Require(ReadProductFile(path));
        ProjectKey project;
        for (size_t i = 0; i < 16; ++i)
            project.ID[i] = static_cast<unsigned char>(std::stoul(identity.substr(i * 2, 2), nullptr, 16));
        DATA_BLOB     input {DWORD(data.size()), Ptr(data.data())}, entropy {16, project.ID.data()};
        ProtectedBlob blob;
        Check(CryptUnprotectData(&input, nullptr, &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &blob.Value) &&
                  blob.Value.cbData == 32,
              "Cannot open project key for this user");
        memcpy(project.Master.Bytes.data(), blob.Value.pbData, 32);
        return project;
    }
    KeyStatus ExportKeys::GetKeyStatus(const std::string& identity) const
    {
        try
        {
            if (identity.empty() || !std::filesystem::exists(Location(m_Folder, identity)))
                return KeyStatus::Missing;
            Load(identity);
            return KeyStatus::Ready;
        }
        catch (const std::exception&)
        {
            return KeyStatus::Unreadable;
        }
    }
    std::string ExportKeys::CreateKey() const
    {
        ProjectKey project;
        Pak::Random(project.ID.data(), 16);
        Pak::Random(project.Master.Bytes.data(), 32);
        Store(project);
        return Identity(project.ID);
    }
    std::string ExportKeys::RotateKey(const std::string& current, bool confirmed) const
    {
        Check(confirmed && !current.empty(), "Confirm changing the project key");
        Location(m_Folder, current);
        return CreateKey();
    }
    void ExportKeys::BackupKey(const std::string& identity, const Path& path, const std::string& password) const
    {
        auto  project = Load(identity);
        Bytes header;
        Append(header, "KKEY", 4);
        Put(header, 1, 2);
        Append(header, project.ID.data(), 16);
        std::array<unsigned char, 16> salt;
        Pak::Random(salt.data(), 16);
        Append(header, salt.data(), 16);
        Put(header, 600000, 4);
        Nonce nonce;
        Pak::Random(nonce.data(), 12);
        Append(header, nonce.data(), 12);
        KeyHandle key(BCRYPT_AES_GCM_ALG_HANDLE, PasswordKey(password, salt.data()));
        Bytes     data(48);
        data.resize(32);
        memcpy(data.data(), project.Master.Bytes.data(), 32);
        Protect(data, header, nonce, &key, true);
        Append(header, data.data(), data.size());
        SaveNew(path, header);
    }
    std::string ExportKeys::ImportKey(const Path&        path,
                                      const std::string& password,
                                      const std::string& current,
                                      bool               confirmed) const
    {
        auto   bytes = Require(ReadProductFile(path, 102));
        Cursor c {bytes};
        Check(bytes.size() == 102 && c.Get(4) == 0x59454b4b && c.Get(2) == 1, "Invalid key backup");
        ProjectKey project;
        memcpy(project.ID.data(), c.Take(16), 16);
        const auto salt = c.Take(16);
        Check(c.Get(4) == 600000, "Unknown backup settings");
        Nonce nonce;
        memcpy(nonce.data(), c.Take(12), 12);
        KeyHandle key(BCRYPT_AES_GCM_ALG_HANDLE, PasswordKey(password, Ptr(salt)));
        Bytes     data(bytes.begin() + c.Pos, bytes.end());
        bytes.resize(c.Pos);
        try
        {
            Protect(data, bytes, nonce, &key, false);
        }
        catch (const std::exception&)
        {
            throw std::runtime_error("Wrong password or damaged key backup");
        }
        memcpy(project.Master.Bytes.data(), data.data(), 32);
        SecureZeroMemory(data.data(), 32);
        auto id = Identity(project.ID);
        Check(id == current || confirmed, "Confirm choosing this project key");
        if (std::filesystem::exists(Location(m_Folder, id)))
            Check(Load(id).Master.Bytes == project.Master.Bytes, "A different key already has this ID");
        else
            Store(project);
        return id;
    }
    void PersonalizePlayer(const Path& executable, const PackageKey& key, bool development, PlayerContent content)
    {
        std::array<unsigned char, 65> resource {};
        resource[0] = development;
        Pak::Random(resource.data() + 1, 32);
        for (size_t i = 0; i < 32; ++i)
            resource[33 + i] = resource[i + 1] ^ key.Bytes[i];
        auto handle = BeginUpdateResourceW(executable.c_str(), FALSE);
        Check(handle != nullptr, "Cannot open player template");
        const auto updated = UpdateResourceW(
            handle, MAKEINTRESOURCEW(10), MAKEINTRESOURCEW(WORD(content)), 0, resource.data(), DWORD(resource.size()));
        SecureZeroMemory(resource.data(), resource.size());
        Check(EndUpdateResourceW(handle, !updated) && updated, "Cannot prepare game player");
    }
    PackageKey ReadPlayerKey(bool& development, PlayerContent content)
    {
        auto handle = FindResourceW(nullptr, MAKEINTRESOURCEW(WORD(content)), MAKEINTRESOURCEW(10));
        Check(handle && SizeofResource(nullptr, handle) == 65, "This player does not match the game package");
        auto data = static_cast<const unsigned char*>(LockResource(LoadResource(nullptr, handle)));
        Check(data && data[0] <= 1);
        development = data[0] != 0;
        PackageKey key;
        for (size_t i = 0; i < 32; ++i)
            key.Bytes[i] = data[33 + i] ^ data[1 + i];
        return key;
    }
} // namespace Kans
#endif
