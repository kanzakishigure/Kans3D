#include "KansEditorCore/Assets/AssetFolderWatch.h"
#include "KansEditorCore/Panels/ContentBrowser/BrowserModel.h"

#ifndef _WIN32
#include <sys/stat.h>
#endif

namespace Kans
{
    namespace fs = std::filesystem;

    std::optional<AssetFolderWatch::Stamp> AssetFolderWatch::Revision(const Path& file)
    {
#ifdef _WIN32
        std::error_code error;
        const auto      time = fs::last_write_time(file, error);
        if (error)
            return {};
        const auto size = fs::file_size(file, error);
        if (error)
            return {};
        return Stamp {time.time_since_epoch().count(), size};
#else
        struct stat info {};
        if (::stat(file.c_str(), &info) != 0 || !S_ISREG(info.st_mode))
            return {};
#ifdef __APPLE__
        const auto time = info.st_mtimespec;
#else
        const auto time = info.st_mtim;
#endif
        return Stamp {int64_t(time.tv_sec) * 1000000000 + time.tv_nsec, uintmax_t(info.st_size)};
#endif
    }

    std::optional<AssetFolderWatch::Stamp> AssetFolderWatch::EntryStamp(const fs::directory_entry& entry)
    {
#ifdef _WIN32
        std::error_code error;
        if (!entry.is_regular_file(error))
            return {};
        const auto time = entry.last_write_time(error);
        if (error)
            return {};
        const auto size = entry.file_size(error);
        if (error)
            return {};
        return AssetFolderWatch::Stamp {time.time_since_epoch().count(), size};
#else
        return AssetFolderWatch::Revision(entry.path());
#endif
    }

    std::optional<AssetFolderWatch::Files> AssetFolderWatch::List(const Path& root, const Files& reported, Reader read)
    {
        Files           files;
        std::error_code error;
        for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, error), end;
             !error && it != end;
             it.increment(error))
        {
            const auto& path = it->path();
            const auto  name = path.filename();
            if (Browser::IsHidden(path))
            {
                it.disable_recursion_pending();
                continue;
            }
            std::error_code entryError;
            if (it->is_directory(entryError))
            {
                if (name == "bin" || name == "obj")
                    it.disable_recursion_pending();
                continue;
            }
            std::optional<Stamp> stamp;
            if (!entryError)
                stamp = path.extension() == ".cs" ? Stamp {} : read(*it);
            if (stamp)
                files.emplace(path, *stamp);
            else if (auto previous = reported.find(path); previous != reported.end())
                files.insert(*previous);
        }
        if (error)
            return {};
#ifdef _WIN32
        // Directory metadata can lag an editor save. Confirm only candidates, using the same stamp as Start.
        auto previous = reported.begin();
        for (auto& [path, stamp] : files)
        {
            while (previous != reported.end() && previous->first < path)
                ++previous;
            if (previous == reported.end())
                break;
            if (previous->first == path && previous->second != stamp)
                stamp = Revision(path).value_or(previous->second);
        }
#endif
        return files;
    }

    void AssetFolderWatch::Open(Path root)
    {
        Close();
        m_Root = std::move(root);
        if (m_Root.empty())
            return;
        m_Reported = m_Last = List(m_Root).value_or(Files {});
        m_Next              = std::chrono::steady_clock::now() + Interval;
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

    AssetFolderWatch::Change AssetFolderWatch::Poll(Time now, Reader read)
    {
        Change change;
        if (m_Root.empty())
            return change;
        if (!m_Listing.valid())
        {
            if (now >= m_Next)
                m_Listing = std::async(std::launch::async, List, m_Root, std::cref(m_Reported), read);
            return change;
        }
        if (m_Listing.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            return change;
        auto files = m_Listing.get();
        ++m_Count;
        m_Next = now + Interval;
        if (!files)
            return change; // An unfinished listing says nothing about the files it did not reach.
        // One long copy must not hide another file that is ready.
        const bool settled = *files == m_Last;
        if (settled && m_Last == m_Reported)
            return change;
        for (const auto& [path, stamp] : *files)
        {
            const auto last = m_Last.find(path);
            if (last == m_Last.end() || last->second != stamp || (!settled && path.extension() == ".cs"))
                continue;
            const auto previous = m_Reported.find(path);
            if (previous == m_Reported.end())
                change.Added.push_back(path);
            else if (previous->second != stamp)
                change.Modified.emplace(path, stamp);
            else
                continue;
            m_Reported.insert_or_assign(path, stamp);
        }
        for (const auto& entry : m_Reported)
            if (!files->count(entry.first) && !m_Last.count(entry.first))
                change.Removed.push_back(entry.first);
        for (const auto& path : change.Removed)
            m_Reported.erase(path);
        m_Last = std::move(*files);
        return change;
    }
} // namespace Kans
