#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <variant>
#include "Kans3D/Asset/AssetError.h"

namespace YAML
{
    class Node;
}

namespace Kans
{
    KANS_EDITOR_API bool AsyncSceneOpenEnabled();

    class SceneOpenQueue
    {
    public:
        using Document = std::variant<std::shared_ptr<const YAML::Node>, AssetError>;
        using Reader   = std::function<Document(const std::filesystem::path&)>;
        struct Result
        {
            std::filesystem::path Path;
            Document              SceneDocument;
        };

        KANS_EDITOR_API          SceneOpenQueue();
        explicit KANS_EDITOR_API SceneOpenQueue(Reader read);
        KANS_EDITOR_API void     Open(std::filesystem::path path);
        KANS_EDITOR_API void     Cancel();
        bool                  IsOpening() const { return m_KeepResult || m_Next.has_value(); }
        KANS_EDITOR_API std::optional<Result> Poll();

    private:
        void                                 StartNext();
        std::optional<std::filesystem::path> m_Next;
        Reader                               m_Read;
        std::future<Result>                  m_Worker;
        bool                                 m_KeepResult = false;
    };
} // namespace Kans
