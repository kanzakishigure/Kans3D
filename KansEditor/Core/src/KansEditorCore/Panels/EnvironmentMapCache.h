#pragma once

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <utility>
#include <vector>

namespace Kans
{
    class EnvironmentMapCache
    {
    public:
        void Invalidate() { m_Complete = false; }

        const std::vector<std::filesystem::path>& List(const std::filesystem::path& projectRoot,
                                                       const std::filesystem::path& assetRoot,
                                                       uint64_t                     assetListingGeneration)
        {
            namespace fs = std::filesystem;
            if (m_ProjectRoot != projectRoot || m_AssetRoot != assetRoot)
            {
                m_ProjectRoot = projectRoot;
                m_AssetRoot   = assetRoot;
                m_Maps.clear();
                Invalidate();
            }
            if (m_Complete && m_Generation == assetListingGeneration)
                return m_Maps;

            m_Complete = false;
            std::vector<fs::path> maps;
            std::error_code       error;
            for (fs::recursive_directory_iterator it(assetRoot, error), end; !error && it != end; it.increment(error))
            {
                if (it->path().extension() == ".hdr" && it->is_regular_file(error))
                    maps.push_back(it->path().lexically_relative(projectRoot));
                if (error)
                    break;
            }
            if (!error)
            {
                std::sort(maps.begin(), maps.end());
                m_Maps       = std::move(maps);
                m_Generation = assetListingGeneration;
                m_Complete   = true;
            }
            return m_Maps;
        }

    private:
        std::filesystem::path              m_ProjectRoot, m_AssetRoot;
        std::vector<std::filesystem::path> m_Maps;
        uint64_t                           m_Generation = 0;
        bool                               m_Complete   = false;
    };
} // namespace Kans
