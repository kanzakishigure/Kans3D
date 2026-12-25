#pragma once
#include <chrono>
#include <filesystem>
#include <functional>
#include <future>
#include <optional>
#include <set>
#include <vector>

namespace Kans
{
    // Notices files that appear in a folder or leave it, whoever wrote them: the tree is listed on another thread about
    // once a second. Changed contents are not reported.
    class AssetFolderWatch
    {
    public:
        using Path  = std::filesystem::path;
        using Files = std::set<Path>;
        using Time  = std::chrono::steady_clock::time_point;
        struct Change
        {
            std::vector<Path> Added, Removed;
            explicit          operator bool() const { return !Added.empty() || !Removed.empty(); }
        };
        static constexpr auto Interval = std::chrono::milliseconds(700);

        ~AssetFolderWatch() { Close(); }
        // What the folder holds now is known; only later changes are reported.
        void Open(Path root);
        void Close();
        // What changed since the last report, once two listings in a row agree: a copy in progress is one change.
        Change Poll(Time now = std::chrono::steady_clock::now());

        size_t Listed() const { return m_Count; } // Finished listings.

        // Every file below the folder but the hidden ones of the Content Browser and script build output.
        // Nothing when the walk could not be finished (a folder was deleted meanwhile).
        static std::optional<Files> List(const Path& root);

    private:
        Path               m_Root;
        Files              m_Reported, m_Last;
        std::future<std::optional<Files>> m_Listing;
        Time               m_Next {};
        size_t             m_Count = 0;
    };
} // namespace Kans
