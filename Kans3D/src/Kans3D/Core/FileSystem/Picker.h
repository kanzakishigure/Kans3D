#pragma once
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace Kans
{
    // Empty extension selects a directory. Cancellation has no error.
    std::optional<std::filesystem::path> PickPath(const std::filesystem::path& initial,
                                                  const std::string&           title,
                                                  const std::string&           extension,
                                                  std::string&                 error);

    class PathPicker
    {
    public:
        using Handler = std::function<void(const std::filesystem::path&)>;
        using Choose  = std::function<decltype(PickPath)>;
        void Start(std::filesystem::path initial,
                   std::string           title,
                   std::string           extension,
                   std::string&          error,
                   Handler               accept,
                   Choose                choose = PickPath);
        bool Pending() const { return bool(m_Request); }
        bool Poll();

    private:
        struct Request;
        std::shared_ptr<Request> m_Request;
    };
} // namespace Kans
