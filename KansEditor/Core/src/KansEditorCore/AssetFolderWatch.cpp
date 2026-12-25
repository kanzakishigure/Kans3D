#include "KansEditorCore/AssetFolderWatch.h"
#include <algorithm>
#include <iterator>
#include "KansEditorCore/Panels/ContentBrowser/BrowserModel.h"

namespace Kans
{
    namespace fs = std::filesystem;

    std::optional<AssetFolderWatch::Files> AssetFolderWatch::List(const Path& root)
    {
        Files           files;
        std::error_code error;
        for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, error), end;
             !error && it != end;
             it.increment(error))
        {
            std::error_code ignored;
            const auto&     path = it->path();
            const auto      name = path.filename();
            if (it->is_directory(ignored))
            {
                if (name == "bin" || name == "obj" || Browser::IsHidden(path))
                    it.disable_recursion_pending();
            }
            else if (!Browser::IsHidden(path))
                files.insert(path);
        }
        if (error)
            return {};
        return files;
    }

    void AssetFolderWatch::Open(Path root)
    {
        Close();
        m_Root = std::move(root);
        if (m_Root.empty())
            return;
        m_Reported = m_Last = List(m_Root).value_or(Files {});
        m_Next = std::chrono::steady_clock::now() + Interval;
    }

    void AssetFolderWatch::Close()
    {
        if (m_Listing.valid())
            m_Listing.wait();
        m_Listing = {};
        m_Root.clear();
        m_Reported.clear();
        m_Last.clear();
    }

    AssetFolderWatch::Change AssetFolderWatch::Poll(Time now)
    {
        Change change;
        if (m_Root.empty())
            return change;
        if (!m_Listing.valid())
        {
            if (now >= m_Next)
                m_Listing = std::async(std::launch::async, List, m_Root);
            return change;
        }
        if (m_Listing.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            return change;
        auto files = m_Listing.get();
        ++m_Count;
        m_Next = now + Interval;
        if (!files)
            return change; // An unfinished listing says nothing about the files it did not reach.
        const bool settled = *files == m_Last;
        m_Last             = std::move(*files);
        if (!settled || m_Last == m_Reported)
            return change;
        std::set_difference(
            m_Last.begin(), m_Last.end(), m_Reported.begin(), m_Reported.end(), std::back_inserter(change.Added));
        std::set_difference(
            m_Reported.begin(), m_Reported.end(), m_Last.begin(), m_Last.end(), std::back_inserter(change.Removed));
        m_Reported = m_Last;
        return change;
    }
} // namespace Kans
