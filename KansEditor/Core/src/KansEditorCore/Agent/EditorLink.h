#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>

namespace Kans
{
    class EditorLink
    {
    public:
        using Json  = nlohmann::json;
        using Clock = std::chrono::steady_clock;
        struct Client
        {
            std::string Name;
            std::shared_ptr<void> Lifetime = std::make_shared<int>(0);
            std::shared_ptr<uint64_t> LogPosition = std::make_shared<uint64_t>(0);
            std::shared_ptr<Json> Pending;
            int         Access  = 1;
            uint64_t    Request = 0;
            bool                      FullAccess = false;
            bool                      AllowCode  = false;
        };
        enum class Decision
        {
            Wait,
            Allow,
            AllowSession
        };
        static Decision
        Authorize(int access, bool write, bool conflict, bool critical, int answer, Clock::duration elapsed)
        {
            if (!write)
                return Decision::Allow;
            if (!access)
                throw std::runtime_error("Read-only client");
            if (conflict)
            {
                if (elapsed >= std::chrono::seconds(5))
                    throw std::runtime_error("Refused after 5 seconds waiting for editor interaction");
                return Decision::Wait;
            }
            if (!critical || access == 2)
                return Decision::Allow;
            if (elapsed >= std::chrono::seconds(60) || answer < 0)
                throw std::runtime_error("refused");
            if (answer == 0)
                return Decision::Wait;
            return answer == 2 ? Decision::AllowSession : Decision::Allow;
        }
        using Handler = std::function<Json(Client&, const std::string&, const Json&, Clock::duration)>;
        static std::string EncodeResult(const Json& result);
        explicit KANS_EDITOR_API EditorLink(const std::filesystem::path& root,
                                            const std::filesystem::path& project = {});
        KANS_EDITOR_API ~EditorLink();
        // Scripted capture uses the same frame queue, access checks and activity list.
        KANS_EDITOR_API void
        SubmitLocal(std::string client, std::string op, Json args, std::function<void(Json)> complete);
        KANS_EDITOR_API void Pump(const Handler& handler);
        KANS_EDITOR_API std::vector<Client*> Clients();
        bool                 Stopped = false;

    private:
        struct Impl;
        std::unique_ptr<Impl> Data;
    };

    class EditorConnection
    {
    public:
        explicit KANS_EDITOR_API
        EditorConnection(const std::filesystem::path& root, bool required, const std::filesystem::path& project = {});
        KANS_EDITOR_API ~EditorConnection();
        KANS_EDITOR_API bool Connected() const;
        std::string    Name = "KansCLI";
        KANS_EDITOR_API nlohmann::json Call(std::string              operation,
                                            nlohmann::json           args,
                                            bool                     readOnly   = false,
                                            bool                     fullAccess = false,
                                            const std::atomic<bool>* cancel     = nullptr);

    private:
        struct Impl;
        std::unique_ptr<Impl> Data;
    };
} // namespace Kans
