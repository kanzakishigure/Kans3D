#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <optional>
#include <vector>

namespace Kans
{
    // List the tree on a worker. The script session watches edits to C# files itself.
    class AssetFolderWatch
    {
    public:
        using Path  = std::filesystem::path;
        using Stamp = std::pair<int64_t, uintmax_t>;
        using Files = std::map<Path, Stamp>;
        using Time  = std::chrono::steady_clock::time_point;
        struct Change
        {
            std::vector<Path> Added, Removed;
            Files             Modified;
            explicit          operator bool() const { return !Added.empty() || !Removed.empty() || !Modified.empty(); }
        };
        static constexpr auto Interval = std::chrono::milliseconds(700);

        ~AssetFolderWatch() { Close(); }
        // What the folder holds now is known; only later changes are reported.
        KANS_EDITOR_API void Open(Path root);
        KANS_EDITOR_API void Close();
        // What changed since the last report, once two listings in a row agree: a copy in progress is one change.
        using Reader = std::optional<Stamp> (*)(const std::filesystem::directory_entry&);
        static KANS_EDITOR_API std::optional<Stamp> EntryStamp(const std::filesystem::directory_entry& entry);
        KANS_EDITOR_API Change Poll(Time now = std::chrono::steady_clock::now(), Reader read = EntryStamp);

        size_t Listed() const { return m_Count; } // Finished listings.

        // Every file below the folder but the hidden ones of the Content Browser and script build output.
        // Nothing when the walk could not be finished (a folder was deleted meanwhile).
        static std::optional<Files> List(const Path& root, const Files& reported = {}, Reader read = EntryStamp);
        static std::optional<Stamp> Revision(const Path& file);

    private:
        Path               m_Root;
        Files              m_Reported, m_Last;
        std::future<std::optional<Files>> m_Listing;
        Time               m_Next {};
        size_t             m_Count = 0;
    };
} // namespace Kans
