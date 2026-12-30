#include "KansEditorCore/Scene/SceneOpenQueue.h"
#include <chrono>
#include <cstdlib>
#include <string_view>
#include <utility>
#include "Kans3D/Core/Debug/Profiler.h"
#include "Kans3D/Scene/Serialization/SceneSerializer.h"

namespace Kans
{
    SceneOpenQueue::SceneOpenQueue() : SceneOpenQueue(SceneSerializer::ReadChecked) {}
    SceneOpenQueue::SceneOpenQueue(Reader read) : m_Read(std::move(read)) {}

    bool AsyncSceneOpenEnabled()
    {
        const char* value = std::getenv("KANS_ASYNC_LOAD");
        return !value || std::string_view(value) != "0";
    }

    void SceneOpenQueue::Open(std::filesystem::path path)
    {
        Cancel();
        m_Next = std::move(path);
        StartNext();
    }

    void SceneOpenQueue::Cancel()
    {
        m_KeepResult = false;
        m_Next.reset();
    }

    void SceneOpenQueue::StartNext()
    {
        if (!m_Next || m_Worker.valid())
            return;
        m_Worker = std::async(std::launch::async, [read = m_Read, path = std::move(*m_Next)] {
            KANS_PROFILE_THREAD("Scene reader");
            auto document = read(path);
            return Result {path, std::move(document)};
        });
        m_Next.reset();
        m_KeepResult = true;
    }

    std::optional<SceneOpenQueue::Result> SceneOpenQueue::Poll()
    {
        if (!m_Worker.valid() || m_Worker.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            return {};
        auto result = m_Worker.get();
        if (std::exchange(m_KeepResult, false))
            return result;
        StartNext();
        return {};
    }
} // namespace Kans
