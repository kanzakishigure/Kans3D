#pragma once
#include <atomic>
#include <filesystem>
#include <mutex>
#include <set>

namespace Kans
{
    // Enabled by the Development player only. Capture relative paths at open time.
    class FileTrace
    {
    public:
        using Paths = std::set<std::filesystem::path>;
        static void Start() { Active = true; }
        static void Opened(const std::filesystem::path& path)
        {
            if (!Active)
                return;
            std::error_code error;
            auto            absolute = std::filesystem::absolute(path, error);
            std::lock_guard lock(Mutex);
            if (Active)
                Files.insert(error ? path : absolute);
        }
        static Paths Finish()
        {
            std::lock_guard lock(Mutex);
            Active = false;
            Paths result;
            result.swap(Files);
            return result;
        }

    private:
        static inline std::atomic<bool> Active {false};
        static inline std::mutex        Mutex;
        static inline Paths             Files;
    };
} // namespace Kans
