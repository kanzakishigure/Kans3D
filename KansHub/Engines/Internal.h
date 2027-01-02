#pragma once
#include "Kans3D/Asset/Product/ContentDigest.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Hub.h"

namespace Kans::Hub
{
    std::string             Read(const fs::path& file);
    void                    Write(const fs::path& file, const std::string& bytes, bool replace = true);
    Scope<ProductStoreLock> Lock(const fs::path& file, bool transient = false);
    Json                    State(const fs::path& home);
    void                    Save(const fs::path& home, const Json& data);
    void                    Notify(const Callback& report, const Progress& progress);
    std::string             HashFile(const fs::path& file, const Callback& report = {});
    std::string             Address(const std::string& base, const std::string& name);
    std::string             VersionBase(const std::string& base, const std::string& id);
    std::string             Fetch(const std::string& url, const Callback& report);
    void CacheArchive(const fs::path& source, const fs::path& output, const Json& manifest, const Callback& report);
    void Download(const Json& part, const std::string& url, const fs::path& path, const Callback& report);
    void
    Extract(const fs::path& archive, const fs::path& stage, uint64_t unpacked, Json& files, const Callback& report);
    Version Inspect(const std::string& id, const Json& row, bool verify);
} // namespace Kans::Hub
